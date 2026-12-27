#!/usr/bin/env python3
"""Tests MMSteamLink on one machine, with a stand-in for Steam.

The stand-in (mock_steam_api.c) plays two Steam users on this machine. A host
helper runs the real MMOnlineServer and a friend's helper relays to it.

  relay: clients that speak the protocol of the server, one connected straight
         to the server and one through the friend's helper.
  prompt: the host's helper in a terminal, where commands are typed.
  games: two headless games, each started by its helper. Needs cage.

Build first:
  cmake -S steam -B steam/build && cmake --build steam/build
  cmake --build server/build
  python3 steam/test/steam_link_test.py [--case relay|prompt|games|all]

The Windows helper can play either side of the relay case under Wine, with
--wine host|friend|both. Build it and the stand-in Steam DLL with winegcc:
  mkdir -p steam/build/wine
  winegcc --target=x86_64-windows -mconsole -o steam/build/wine/MMSteamLink.exe steam/MMSteamLink.c \
      -lws2_32 -luser32 -ladvapi32
  winegcc --target=x86_64-windows -shared -o steam/build/wine/steam_api64.dll steam/test/mock_steam_api.c -lws2_32
Wine runs without a display. A Windows host uses a server that the test
starts (Wine cannot stop a Linux program the Windows way).
"""

import argparse
import json
import os
import pty
from pathlib import Path
import random
import re
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "server", "test"))
sys.path.insert(0, os.path.join(REPO, "debug_scripts"))

from mmo_proxy_test import WorldClient  # noqa: E402

HOST_ID = 76561197960265729
FRIEND_ID = 76561197960265730
STRANGER_ID = 76561197960265731


def free_mock_port_base():
    """The stand-in Steam: user N listens on UDP port base + N % 1000. Each run
    takes a free base, so runs at the same time do not mix."""
    rng = random.SystemRandom()
    for _ in range(100):
        base = rng.randrange(20000, 60000, 1000)
        socks = []
        try:
            for user in (HOST_ID, FRIEND_ID, STRANGER_ID):
                sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                socks.append(sock)
                sock.bind(("127.0.0.1", base + user % 1000))
            return base
        except OSError:
            continue
        finally:
            for sock in socks:
                sock.close()
    raise RuntimeError("no free UDP ports for the stand-in Steam")


MOCK_PORT_BASE = free_mock_port_base()


class Side:
    """One helper in its own folder, as one Steam user."""

    def __init__(self, root, name, steam_id, args, wine=False):
        self.name = name
        self.wine = wine
        self.dir = os.path.join(root, name.lower())
        os.makedirs(self.dir, exist_ok=True)
        self.env = dict(os.environ)
        if wine:
            # The DLL goes next to the helper, where it looks first.
            self.exe = os.path.join(self.dir, "MMSteamLink.exe")
            shutil.copy(args.wine_helper, self.exe)
            shutil.copy(args.wine_mock, os.path.join(self.dir, "steam_api64.dll"))
            self.command = ["wine", self.exe]
            self.env.update(
                {
                    "WINEPREFIX": args.wine_prefix,
                    "WINEDEBUG": "-all",
                    "WINEDLLOVERRIDES": "mscoree,mshtml=",
                    "DISPLAY": "",
                    "WAYLAND_DISPLAY": "",
                }
            )
        else:
            self.exe = os.path.join(self.dir, "MMSteamLink")
            shutil.copy(args.helper, self.exe)
            self.command = [self.exe]
            self.env["MMSTEAMLINK_STEAM_LIB"] = args.mock
        self.env.update(
            {
                "MOCK_STEAM_DIR": root,
                "MOCK_STEAM_ID": str(steam_id),
                "MOCK_STEAM_NAME": name,
                "MOCK_STEAM_PORT_BASE": str(MOCK_PORT_BASE),
            }
        )
        self.process = None
        self.out_path = os.path.join(self.dir, "helper.out")

    def start(self, arguments, busy=0, stdin=subprocess.DEVNULL):
        env = dict(self.env)
        if busy:
            env["MOCK_STEAM_BUSY"] = str(busy)
        self.out = open(self.out_path, "w", encoding="utf-8")
        self.process = subprocess.Popen(
            self.command + arguments + ["--quiet-errors"],
            env=env,
            stdin=stdin,
            stdout=self.out,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )

    def output(self):
        with open(self.out_path, "r", encoding="utf-8", errors="replace") as handle:
            return handle.read().replace("\r\n", "\n")

    def session_log(self, name="relay.log"):
        files = list(Path(self.dir, "logs").glob("MMOnline-*/" + name))
        return files[0].read_text(errors="replace") if len(files) == 1 else ""

    def wait_for(self, pattern, seconds=10.0, session=False):
        read = self.session_log if session else self.output
        deadline = time.time() + seconds
        while time.time() < deadline:
            match = re.search(pattern, read())
            if match:
                return match
            if self.process.poll() is not None:
                return re.search(pattern, read())
            time.sleep(0.1)
        return None

    def wait_for_server(self, text, seconds=5.0):
        deadline = time.time() + seconds
        while time.time() < deadline:
            if text in Path(self.dir, "MMOnlineServer.log").read_text(errors="replace"):
                return True
            time.sleep(0.1)
        return False

    def stop(self):
        if self.process is None or self.process.poll() is not None:
            return
        # Wine turns SIGINT into Ctrl+C for the Windows program.
        os.killpg(self.process.pid, signal.SIGINT if self.wine else signal.SIGTERM)
        try:
            self.process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            os.killpg(self.process.pid, signal.SIGKILL)
            self.process.wait()


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def send_as_stranger(host_id, frame):
    """A Steam user who is not in the lobby sends straight to the host."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    data = struct.pack("<QI", STRANGER_ID, 0) + frame
    sock.sendto(data, ("127.0.0.1", MOCK_PORT_BASE + host_id % 1000))
    sock.close()


def run_relay(args):
    results = []

    def check(ok, message):
        results.append((bool(ok), message))

    root = tempfile.mkdtemp(prefix="mmsl")
    server_port = free_port()
    local_port = free_port()
    host = Side(root, "Hosty", HOST_ID, args, args.wine in ("host", "both"))
    friend = Side(root, "Friendo", FRIEND_ID, args, args.wine in ("friend", "both"))
    clients = []
    server = None
    keyboard = None
    try:
        if host.wine:
            log = open(os.path.join(host.dir, "MMOnlineServer.log"), "w", encoding="utf-8")
            state = os.path.join(host.dir, "mmo_server_state.json")
            server = subprocess.Popen(
                [args.server, "tls=0", "profiles=0", "--port", str(server_port), "--state", state], stdout=log, stderr=subprocess.STDOUT
            )
            time.sleep(1.0)
            host.start(["host", "--no-game", "--no-server", "--port", str(server_port)])
        else:
            keyboard, terminal = pty.openpty()
            host.start(["host", "--no-game", "--port", str(server_port), "--server-exe", args.server], stdin=terminal)
            os.close(terminal)
        lobby_match = host.wait_for(r"\n    (\d+)\n", 60 if host.wine else 10)
        check(lobby_match, "the host made a lobby")
        if not lobby_match:
            print(host.output())
            return results
        lobby = lobby_match.group(1)
        if not host.wine:
            check("Server running on port %d" % server_port in host.output(), "the host started the server")
        with open(os.path.join(root, "presence_%d.txt" % HOST_ID), encoding="utf-8") as handle:
            presence = handle.read()
        check("connect=+connect_lobby %s" % lobby in presence, "Steam friends see Join Game (rich presence)")

        # Steam is busy for every 7th message, so the friend's helper must retry.
        blocked = 3 if host.wine else 4  # after Beta, Thief and Gamma
        friend.env["MOCK_STEAM_BLOCK_STREAM"] = str(blocked)
        friend.start(["join", lobby, "--no-game", "--local-port", str(local_port)], busy=7)
        check(friend.wait_for(r"Joined .*'s game", 60 if friend.wine else 10), "the friend joined the lobby")
        check(friend.wait_for(r"Start the game yourself.*port %d" % local_port), "the friend listens for the game")

        alpha = WorldClient(server_port, "Alpha", 0x6F)
        clients.append(alpha)
        beta = WorldClient(local_port, "Beta", 0x6F)
        clients.append(beta)
        save_id = alpha.room_info.get("saveId")
        check(save_id and beta.room_info.get("saveId") == save_id, "the friend got the room from the server: %s" % save_id)
        check(host.wait_for(r"Friend 730 connected"), "the host let the lobby member in")

        if not host.wine:
            # Only the host's game gets the key of the room from the helper.
            thief = WorldClient(local_port, "Thief", 0x6F, room="trap", handshake={"roomOwner": True})
            check(thief.room_info.get("room") == "trap" and host.wait_for_server("Thief is not the room owner"),
                  "a friend cannot say that they are the host")
            thief.close()

        if not host.wine:
            check(host.wait_for("Type /help"), "the host is told about the commands")
            os.write(keyboard, b"/help\n")
            check(host.wait_for(r"\n/settime "), "the commands of the server show in the terminal of the host")
            for client in (alpha, beta):
                client.clock(1)
            os.write(keyboard, b"/settime 2 14:30\n")
            check(host.wait_for(r"now day 2, 14:30"), "the host sees the answer of the server")
            days = [None, None]
            for index, client in enumerate((alpha, beta)):
                deadline = time.time() + 5
                while days[index] != 2 and time.time() < deadline:
                    days[index] = (client.expect("WORLD_TIME") or {}).get("day")
            check(days == [2, 2], "the clock of the host's command reached both players: %s" % days)
            beta.send({"type": "CHAT", "text": "quiet?"})
            line = alpha.expect("CHAT")
            while line and line.get("system"):
                line = alpha.expect("CHAT")
            check(line and (line["name"], line["text"]) == ("Beta", "quiet?"), "a chat line of the friend reached the host")
            # Too long for the server and with a q later on, which must not stop the host.
            os.write(keyboard, b"/say " + b"q " * 1500 + b"\n")
            check(alpha.expect("CHAT") and host.process.poll() is None, "a long line does not stop the host")

        world = beta.load_world()
        check("codes" in world, "the friend got the whole world through Steam")
        alpha.load_world()
        alpha.flag(0, 5, keep=True)
        flag = beta.expect("WORLD_FLAG")
        check(flag and flag["changes"][0]["bit"] == 5, "a flag of the host reached the friend")
        beta.flag(0, 6, keep=True)
        flag = alpha.expect("WORLD_FLAG")
        check(flag and flag["changes"][0]["bit"] == 6, "a flag of the friend reached the host")

        # Many messages in a row, bigger than one Steam frame together.
        for bit in range(7, 32):
            beta.flag(1, bit, keep=True)
        got = set()
        deadline = time.time() + 10
        while len(got) < 25 and time.time() < deadline:
            packet = alpha.expect("WORLD_FLAG", 1.0)
            if packet:
                got.update(change["bit"] for change in packet["changes"] if change["word"] == 1)
        check(len(got) == 25, "25 flags in a row arrived in full, with Steam busy now and then (%d)" % len(got))

        # A second connection of the friend's game is a second stream.
        gamma = WorldClient(local_port, "Gamma", 0x6F)
        clients.append(gamma)
        check(gamma.room_info.get("saveId") == save_id, "a second stream of the friend works next to the first")
        gamma.close()
        clients.remove(gamma)
        time.sleep(1.0)
        state = None
        deadline = time.time() + 5
        while time.time() < deadline:
            packet = alpha.expect("ALL_CLIENT_STATE", 1.0)
            if packet:
                state = packet
                if not any(entry.get("name") == "Gamma" for entry in packet["state"]):
                    break
        names = sorted(entry.get("name") for entry in (state or {}).get("state", []))
        check(names == ["Alpha", "Beta"], "the server saw the closed stream go: %s" % names)

        # Somebody who is not in the lobby is ignored.
        with open(os.path.join(host.dir, "MMOnlineServer.log"), encoding="utf-8") as handle:
            before = handle.read().count("connection from client")
        send_as_stranger(HOST_ID, struct.pack("<BI", 1, 99))
        check(host.wait_for(r"Ignored a connection from %d" % STRANGER_ID), "the host ignored a stranger")
        time.sleep(0.5)
        with open(os.path.join(host.dir, "MMOnlineServer.log"), encoding="utf-8") as handle:
            after = handle.read().count("connection from client")
        check(after == before, "the stranger got no connection to the server")

        # Steam never accepts the OPEN of this stream. The first must still
        # work in both directions before the three-second retry timeout.
        stalled = socket.create_connection(("127.0.0.1", local_port))
        clients.append(stalled)
        check(friend.wait_for("Mock blocking stream %d" % blocked, session=True), "Steam diagnostics captured for a blocked stream")
        beta.flag(2, 3, keep=True)
        flag = alpha.expect("WORLD_FLAG", 1.0)
        check(flag and flag["changes"][0]["bit"] == 3, "a blocked stream does not stall another sender")
        alpha.flag(2, 4, keep=True)
        flag = beta.expect("WORLD_FLAG", 1.0)
        check(flag and flag["changes"][0]["bit"] == 4, "a blocked stream does not stall incoming messages")

        for client in clients:
            client.close()
        clients.clear()
        friend.stop()
        check(re.search(r"Sent \d+ bytes, received \d+ bytes", friend.output()), "the friend's helper stopped cleanly")
        host.stop()
        for side in (host, friend):
            output = side.session_log()
            check("Session logs:" in side.output() and "Stream opened:" in output and
                  "slowest_pass_ms=" in output and "Steam shutdown complete" in output and
                  "MMSteamLink exit code 0" in output, "%s logged relay activity and shutdown" % side.name)
            check("Mock shutdown: 0 open sessions, dispatched after leave: 1" in output
                  and "Mock left lobby with sessions open" not in output,
                  "%s closed Steam sessions before leaving and dispatched before shutdown" % side.name)
        check(re.search(r"retries=[1-9]", friend.session_log()), "the friend logged retries during congestion")
        if not host.wine:
            check("stopped, state saved" in host.session_log("server.log"), "host archived the final server log")
        if server is not None:
            server.send_signal(signal.SIGTERM)
            server.wait(timeout=10)
        with open(os.path.join(host.dir, "MMOnlineServer.log"), encoding="utf-8") as handle:
            check("stopped, state saved" in handle.read(), "the host stopped the server and it saved the room")
        check(host.process.returncode == 0, "the host's helper ended without an error")
    finally:
        for client in clients:
            client.close()
        friend.stop()
        host.stop()
        if server is not None and server.poll() is None:
            server.kill()
            server.wait()
        if args.keep:
            print("  files: %s" % root)
        else:
            shutil.rmtree(root, ignore_errors=True)
    return results


def run_prompt(args):
    """The helper of the host in a terminal: the prompt, and a message while something is typed."""
    from server_relay_test import screen

    root = tempfile.mkdtemp(prefix="mmsl")
    host = Side(root, "Hosty", HOST_ID, args)
    keyboard, terminal = pty.openpty()
    mode = termios.tcgetattr(terminal)
    port = free_port()
    output = b""

    def shows(last, seconds=10.0):
        nonlocal output
        deadline = time.time() + seconds
        while time.time() < deadline:
            while select.select([keyboard], [], [], 0.2)[0]:
                output += os.read(keyboard, 65536)
            if screen(output)[-1] == last:
                return screen(output)
        print("\n".join(screen(output)[-6:]))
        return None

    try:
        host.process = subprocess.Popen(
            host.command + ["host", "--no-game", "--port", str(port), "--server-exe", args.server, "--quiet-errors"],
            env=host.env, stdin=terminal, stdout=terminal, stderr=terminal, start_new_session=True)
        yield bool(shows("command:")), "the host has a prompt for commands"
        os.write(keyboard, b"/timx\x7f")
        yield bool(shows("command: /tim")), "it shows what is typed"
        # Any message of the helper: a friend who is not in the lobby.
        send_as_stranger(HOST_ID, struct.pack("<BI", 1, 99))
        rows = shows("command: /tim")
        time.sleep(0.5)
        rows = shows("command: /tim")
        yield rows and "Ignored a connection" in rows[-2], "a message goes above it, and the text stays"
        os.write(keyboard, b"e\r")
        time.sleep(0.5)
        rows = shows("command:")
        yield rows and rows[-3:-1] and "command: /time" in rows and any(
            row.startswith("The clock of the room") for row in rows), "Enter sends it to the server"
        os.write(keyboard, b"q\r")
        host.process.wait(timeout=15)
        yield host.process.returncode == 0 and termios.tcgetattr(terminal) == mode, \
            "q stops, and the terminal works as before"
    finally:
        host.stop()
        os.close(keyboard)
        os.close(terminal)
        shutil.rmtree(root, ignore_errors=True)


def write_game_wrapper(side, home, run_dir, index):
    """The helper starts this as the game: a headless game in cage."""
    runtime = os.path.join(run_dir, "wl-%d" % index)
    os.makedirs(runtime, mode=0o700, exist_ok=True)
    path = os.path.join(side.dir, "game.sh")
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(
            "#!/bin/sh\n"
            "echo $$ > '%s/game.pid'\n"
            "unset DISPLAY WAYLAND_DISPLAY\n"
            "export SHIP_HOME='%s' XDG_RUNTIME_DIR='%s' WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 "
            "SDL_VIDEODRIVER=wayland\n"
            "exec cage -- '%s' > '%s/game.out' 2>&1\n" % (side.dir, home, runtime, args_game(), side.dir)
        )
    os.chmod(path, 0o755)
    return path


def args_game():
    return os.path.join(REPO, "build", "mm", "2s2h.elf")


def stop_game(side):
    try:
        with open(os.path.join(side.dir, "game.pid"), encoding="utf-8") as handle:
            pid = int(handle.read().strip())
        os.killpg(pid, signal.SIGTERM)
        time.sleep(2)
        os.killpg(pid, signal.SIGKILL)
    except (OSError, ValueError):
        pass


def run_games(args):
    import boss_test

    results = []

    def check(ok, message):
        results.append((bool(ok), message))

    if shutil.which("cage") is None:
        return [(False, "cage is needed for the games")]
    root = tempfile.mkdtemp(prefix="mmsg")
    server_port = free_port()
    local_port = free_port()
    # Reproduce a developer checkout for the host and a one-folder release for the guest.
    host = Side(root, "steam/build", HOST_ID, args)
    host.name = host.env["MOCK_STEAM_NAME"] = "Hosty"
    friend = Side(root, "Friendo", FRIEND_ID, args)

    class Options:
        template = os.path.join(REPO, "2ship2harkinian.json")
        mute = True
        # The games run here, not under Wine.
        wine_player = None
        wine_game = None
        wine_prefix = None

    place = dict(boss_test.PLACES["story"], fresh_save=False)
    homes = []
    try:
        for index, side in enumerate((host, friend)):
            home = os.path.join(root, "home-%d" % index)
            # The address in the settings is wrong on purpose: MMO_SERVER wins.
            boss_test.prepare_home(Options, home, "Wrong", 1, place, index, 0)
            # A normal installation has multiplayer debug logging disabled.
            settings = Path(home, "2ship2harkinian.json")
            config = json.loads(settings.read_text())
            config["CVars"]["gMMOnline"]["Debug"] = 0
            config["CVars"].setdefault("gEnhancements", {}).setdefault("Cutscenes", {})["SkipToFileSelect"] = 0
            settings.write_text(json.dumps(config))
            homes.append(home)
        host_game = write_game_wrapper(host, homes[0], root, 0)
        friend_game = write_game_wrapper(friend, homes[1], root, 1)

        Path(root, "CMakeLists.txt").touch()
        Path(root, "steam", "MMSteamLink.c").touch()
        Path(root, "server/build").mkdir(parents=True)
        Path(root, "build/mm").mkdir(parents=True)
        Path(root, "server/build/MMOnlineServer").symlink_to(Path(args.server).resolve())
        Path(root, "build/mm/2s2h.elf").symlink_to(host_game)
        Path(friend.dir, "2ship.appimage").symlink_to(friend_game)
        host.start(["host", "--port", str(server_port)])
        lobby_match = host.wait_for(r"\n    (\d+)\n")
        check(lobby_match, "the host made a lobby and started its game")
        if not lobby_match:
            print(host.output())
            return results
        time.sleep(8)
        friend.start(["join", lobby_match.group(1), "--local-port", str(local_port)])
        check(friend.wait_for(r"Started the game"), "the friend's helper started the game")

        deadline = time.time() + 60
        host_log = friend_log = ""
        while time.time() < deadline:
            time.sleep(3)
            host_log = boss_test.read_game_log(homes[0])
            friend_log = boss_test.read_game_log(homes[1])
            if "Notice: Friendo joined" in host_log and re.search(r"packets \(player [1-9]", friend_log):
                break
        check("Connecting to 127.0.0.1:%d" % server_port in host_log, "the host's game used MMO_SERVER")
        check("Connecting to 127.0.0.1:%d" % local_port in friend_log, "the friend's game went to its helper")
        check("Notice: Friendo joined" in host_log, "the host's game saw the friend join, with the Steam name")
        for side in (host, friend):
            game = side.session_log("game.log")
            check("[MMOnline] Connected" in game and "peak batch" in game and "longest gap" in game,
                  "%s logged the game connection and packet timing" % side.name)
            check("Client queues in/out" in game and "skipped snapshots" in game and "blocked writes" in game,
                  "%s logged queue sizes, skipped movement and blocked writes" % side.name)
        check(re.search(r"packets \(player [1-9]", friend.session_log("game.log")),
              "the friend's session log recorded player updates with Debug off")
        with open(os.path.join(host.dir, "MMOnlineServer.log"), encoding="utf-8") as handle:
            server_log = handle.read()
        check("as Hosty (the room owner)" in server_log, "the host's game showed the key of the room")
        check("as Friendo (the room of the owner)" in server_log, "the friend's game plays in the room of the host")
        check("as Hosty" in server_log and "as Friendo" in server_log, "the server knows both by their Steam names")
    finally:
        for side in (friend, host):
            side.stop()
            stop_game(side)
        if args.keep:
            print("  files: %s" % root)
        else:
            shutil.rmtree(root, ignore_errors=True)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--case", choices=("relay", "prompt", "games", "all"), default="relay")
    parser.add_argument("--helper", default=os.path.join(REPO, "steam", "build", "MMSteamLink"))
    parser.add_argument("--mock", default=os.path.join(REPO, "steam", "build", "libsteam_api_mock.so"))
    parser.add_argument("--server", default=os.path.join(REPO, "server", "build", "MMOnlineServer"))
    parser.add_argument("--keep", action="store_true", help="keep the files of the run")
    parser.add_argument("--wine", choices=("none", "host", "friend", "both"), default="none",
                        help="run the Windows helper under Wine on that side of the relay case")
    parser.add_argument("--wine-helper", default=os.path.join(REPO, "steam", "build", "wine", "MMSteamLink.exe"))
    parser.add_argument("--wine-mock", default=os.path.join(REPO, "steam", "build", "wine", "steam_api64.dll"))
    parser.add_argument("--wine-prefix", default=os.environ.get("WINEPREFIX") or os.path.expanduser("~/.cache/mmsl-wineprefix"))
    args = parser.parse_args()

    results = []
    if args.case in ("relay", "all"):
        print("== relay ==", flush=True)
        part = run_relay(args)
        for ok, message in part:
            print("  %s %s" % ("PASS" if ok else "FAIL", message), flush=True)
        results += part
    if args.case in ("prompt", "all") or (args.case == "relay" and args.wine not in ("host", "friend", "both")):
        print("== prompt ==", flush=True)
        part = list(run_prompt(args))
        for ok, message in part:
            print("  %s %s" % ("PASS" if ok else "FAIL", message), flush=True)
        results += part
    if args.case in ("games", "all"):
        print("== games ==", flush=True)
        part = run_games(args)
        for ok, message in part:
            print("  %s %s" % ("PASS" if ok else "FAIL", message), flush=True)
        results += part
    failed = [message for ok, message in results if not ok]
    print("\n%s" % ("all checks passed" if not failed else "%d failed" % len(failed)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

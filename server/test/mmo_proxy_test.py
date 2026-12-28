#!/usr/bin/env python3
"""Two-client proxy tests for MM Online.

The script starts its own relay server, a proxy in front of it, and two game
clients. The proxy changes the NPC packets of client 1, so the follower
(client 2) can be checked.

Case 1, stable match: the first NPC entry is sent twice with the same id and
params, first with a bogus home and then with its real home at x+100. The
follower must skip the bogus entry and move to the real target.

Case 2, server clock: the server owns the clock and ticks it. In three phases
the proxy reports clock 0x2AAA, pauses only client 1, then pauses both clients.
The clock must run in the first two phases and stop in the last one. The
follower must take the clock from the server.

Case 5, shared world: two plain socket clients talk to the server without a
game. The server must relay flags, items and torches, count a door or chest
only once, reset the right things on a new cycle, give the world to a player
who joins late and keep it over a restart.

Case 6, enemy spawn: the proxy adds one ENEMY_SPAWN packet from client 1. The
server must pass it to client 2, because client 2 is near client 1. Client 2
must make the enemy without sending a duplicate spawn.

The script uses its own ports and stops only the processes it started. It
returns exit code 0 when every case passes.

Usage:
    python3 server/test/mmo_proxy_test.py
    python3 server/test/mmo_proxy_test.py --case stable
    python3 server/test/mmo_proxy_test.py --help
"""

import argparse
import json
import math
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
import scene_drift
from concurrent.futures import ThreadPoolExecutor

SYNC_RE = re.compile(
    r"^\[(\d+):(\d+):(\d+)\.(\d+)\].*NPC sync: client (\d+) matched (\d+) moved (\d+) "
    r"skippedFar (\d+) skippedHome (\d+) clock 0x([0-9A-Fa-f]+) day (\d+)"
    r"(?: first id (-?\d+) x (-?[\d.]+) target (-?[\d.]+))?"
)

ENEMY_RE = re.compile(
    r"^\[(\d+):(\d+):(\d+)\.(\d+)\].*Enemy sync: master (\d+) matched (\d+) moved (\d+) "
    r"skippedFar (\d+) skippedHome (\d+)"
    r"(?: furthest id (-?\d+) home (-?[\d.]+) at \((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\) "
    r"target \((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\))?"
    r"(?: first id (-?\d+) home (-?[\d.]+) hp (-?\d+) poses \d+/\d+ ai \d+ at \((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\) "
    r"target \((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\))?"
)

DEATH_RE = re.compile(
    r"Enemy death: client (\d+) killed id (-?\d+) home (-?[\d.]+) at \((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\)"
)

CLOCK = 0x2AAA
CLOCK_TOLERANCE = 0x200
CLOCK_PHASE_SECONDS = 15
TWO_CLIENTS_ENTRANCE = 53760  # East Clock Town
# South Clock Town, at the gate by the Happy Mask Salesman. The server clock
# starts only here.
SOUTH_CLOCK_TOWN_ENTRANCE = 55296
ENEMY_ENTRANCE = 21504  # Termina Field, spawn 0

# Termina Field has four Deku Babas on open ground. The test puts both
# clients 700 units east of the first one, so at least two are in range.
# These numbers come from the room actor list of the game data.
DEKUBABA_ID = 0x33
DEKUBABA_HOME_X = (-2208.0, -1121.0, 673.0, 2000.0)
ENEMY_SHIFT_X = 150.0
ENEMY_POS = (-1508.0, -222.0, 3498.0)


def recv_exact(sock, count):
    data = b""
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            return None
        data += chunk
    return data


# A compressed frame has the top bit of its length set. It is a piece of one raw
# deflate stream per connection and direction, sent without the last 4 bytes of
# its sync flush (see mm/2s2h/Network/FrameCodec.h).
COMPRESSED_BIT = 0x80000000
SYNC_TAIL = b"\x00\x00\xff\xff"
MAX_FRAME = 4 * 1024 * 1024


def new_inflater():
    return zlib.decompressobj(-15)


def recv_frame(sock, inflater):
    """Returns the JSON text of the next frame, or None when the connection ends."""
    head = recv_exact(sock, 4)
    if head is None:
        return None
    (length,) = struct.unpack("<I", head)
    compressed = bool(length & COMPRESSED_BIT)
    length &= ~COMPRESSED_BIT
    if length > MAX_FRAME or (length == 0 and not compressed):
        return None
    body = recv_exact(sock, length)
    if body is None:
        return None
    return inflater.decompress(body + SYNC_TAIL) if compressed else body


class Proxy:
    """Relays TCP frames between the clients and the server.

    ``rewrite`` is called for every JSON packet from a client to the server.
    """

    def __init__(self, listen_port, server_port):
        self.listen_port = listen_port
        self.server_port = server_port
        self.rewrite = None
        self.observe = self._observe  # returns False to drop a packet of the server
        self.accepting = True
        self.world_times = []
        self.deaths = []
        self.death_senders = []
        self.spawns = []
        self.alpha_text = ""
        self.beta_text = ""
        self.notes = []
        self.socket = None

    def _observe(self, pkt):
        """Records the clock, death and spawn packets that the server sends."""
        if pkt.get("type") == "ENEMY_SPAWN":
            self.spawns.append(pkt)
            if len(self.spawns) == 1:
                self.note("server relayed a spawn id=%s to client %s" % (pkt.get("id"), pkt.get("clientId")))
            return

        if pkt.get("type") == "ENEMY_DEATH":
            entry = (int(pkt.get("id", -1)), round(float(pkt.get("homeX", 0.0))))
            self.deaths.append(entry)
            self.death_senders.append(int(pkt.get("clientId", -1)))
            if len(self.deaths) == 1:
                self.note("death id=%d v=%d" % entry)
            return

        if pkt.get("type") != "WORLD_TIME":
            return
        entry = (time.time(), int(pkt.get("time", -1)), int(pkt.get("day", -1)))
        self.world_times.append(entry)
        if len(self.world_times) == 1:
            self.note("server clock 0x%04X day %d" % entry[1:])

    def note(self, text):
        self.notes.append(text)
        print("  proxy: " + text, flush=True)

    def start(self):
        # A previous case can hold the port for a moment. Wait for it.
        deadline = time.time() + 10.0
        while True:
            sock = socket.socket()
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            try:
                sock.bind(("127.0.0.1", self.listen_port))
                sock.listen(4)
            except OSError:
                sock.close()
                if time.time() > deadline:
                    raise
                time.sleep(0.5)
                continue
            self.socket = sock
            break
        threading.Thread(target=self._accept, args=(sock,), daemon=True).start()

    def stop(self):
        if self.socket is not None:
            # shutdown() wakes the accept() thread, so the port is really free.
            try:
                self.socket.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                self.socket.close()
            except OSError:
                pass
            self.socket = None

    def _accept(self, listener):
        while True:
            try:
                client, _ = listener.accept()
            except OSError:
                return
            if not self.accepting:
                client.close()
                continue
            threading.Thread(target=self._handle, args=(client,), daemon=True).start()

    def _handle(self, client):
        try:
            upstream = socket.create_connection(("127.0.0.1", self.server_port))
        except OSError:
            client.close()
            return
        threading.Thread(target=self._pump, args=(client, upstream, True), daemon=True).start()
        threading.Thread(target=self._pump, args=(upstream, client, False), daemon=True).start()

    def _pump(self, src, dst, rewrite):
        # The proxy sends everything on as plain frames. Both sides accept them.
        inflater = new_inflater()
        try:
            while True:
                body = recv_frame(src, inflater)
                if body is None:
                    break
                if rewrite and self.rewrite is not None:
                    try:
                        result = self.rewrite(json.loads(body))
                        if result is None:  # simulate a lost connection
                            break
                        if isinstance(result, list):
                            # The rewriter added packets of its own.
                            for item in result:
                                data = json.dumps(item).encode()
                                dst.sendall(struct.pack("<I", len(data)) + data)
                            continue
                        body = json.dumps(result).encode()
                    except Exception as exc:  # a broken test must not kill the proxy
                        print("  proxy: rewrite failed: %s" % exc, flush=True)
                elif not rewrite and self.observe is not None:
                    try:
                        if self.observe(json.loads(body)) is False:
                            continue
                    except Exception as exc:  # a broken test must not kill the proxy
                        print("  proxy: observe failed: %s" % exc, flush=True)
                dst.sendall(struct.pack("<I", len(body)) + body)
        except OSError:
            pass
        finally:
            for sock in (src, dst):
                try:
                    sock.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
                try:
                    sock.close()
                except OSError:
                    pass


class StableMatchRewriter:
    """Present an invalid home first, followed by the real home with a shifted target."""

    def __init__(self, proxy):
        self.proxy = proxy
        self.key = None

    def __call__(self, pkt):
        if pkt.get("type") != "NPC_UPDATE" or pkt.get("clientId") != 1:
            return pkt
        for row in pkt.get("npcs") or []:
            if len(row) < 8:
                continue
            if self.key is None:
                self.key = row[:5]
                self.proxy.note("shift id=%d" % row[0])
            if row[:5] != self.key:
                continue
            bad, good = list(row), list(row)
            bad[2] += 5000
            bad[5] -= 300
            good[5] += 100
            pkt["npcs"] = [bad, good]
            break
        return pkt


class EnemyRewriter:
    """Moves every enemy entry of client 1 by +150 on x."""

    def __init__(self, proxy):
        self.proxy = proxy
        self.shifted = 0
        self.saw_baba = False

    def __call__(self, pkt):
        if pkt.get("type") != "ENEMY_UPDATE" or pkt.get("clientId") != 1:
            return pkt

        enemies = pkt.get("enemies") or []
        if not enemies:
            return pkt

        # The client logs the first matched enemy. Keep the target in that sample.
        enemies.sort(key=lambda row: row[0] != DEKUBABA_ID)
        if not self.saw_baba:
            for entry in enemies:
                if len(entry) >= 12 and int(entry[0]) == DEKUBABA_ID:
                    print(
                        "  proxy: authority baba v%d at x=%.0f z=%.0f" % (int(entry[1]), entry[5], entry[7]),
                        flush=True,
                    )
                    self.saw_baba = True

        for entry in enemies:
            if len(entry) >= 12:
                entry[5] = float(entry[5]) + 150.0
                self.shifted += 1

        if self.shifted == len(enemies):
            self.proxy.note("enemy shift count=%d by=+150" % len(enemies))
        return pkt


class ServerClockRewriter:
    """Reports clock 0x2AAA, then pauses one client, then both."""

    def __init__(self, proxy):
        self.proxy = proxy
        self.start = None
        self.phase = 0

    def __call__(self, pkt):
        if pkt.get("type") != "TIME_STATE":
            return pkt

        now = time.time()
        if self.start is None:
            self.start = now
            self.proxy.note("phase1 epoch=%.3f" % now)

        phase = min(2, int((now - self.start) // CLOCK_PHASE_SECONDS))
        if phase != self.phase:
            self.phase = phase
            self.proxy.note("phase%d epoch=%.3f" % (phase + 1, now))

        if pkt.get("clientId") == 1:
            pkt["time"] = CLOCK
            pkt["day"] = 1
            if phase >= 1:
                pkt["paused"] = True
        elif phase >= 2:
            pkt["paused"] = True

        return pkt


def prepare_home(repo, template, dest, name, port, entrance=53760, pos=(0.0, 0.0, 0.0), extra_cvars=None, room=0):
    """Creates one SHIP_HOME for a test client."""
    os.makedirs(dest, exist_ok=True)

    with open(template, "r", encoding="utf-8") as handle:
        config = json.load(handle)

    cvars = config.setdefault("CVars", {})
    cvars.setdefault("gMMOnline", {}).update(
        {
            "Debug": 1,
            "Enabled": 1,
            "Host": "127.0.0.1",
            "Name": name,
            "Port": port,
            "Room": "default",
            "ShowOtherPlayers": 1,
        }
    )
    cvars["gMMOnline"].update(extra_cvars or {})
    cvars.setdefault("gSettings", {}).setdefault("Audio", {})["MasterVolume"] = 0.0
    # With this on, the game ignores the warp point below.
    cvars.setdefault("gEnhancements", {}).setdefault("Cutscenes", {})["SkipToFileSelect"] = 0
    config["WarpPoints"] = {
        "Test": {
            "bootToPoint": True,
            "entranceId": entrance,
            "pos": {"x": pos[0], "y": pos[1], "z": pos[2]},
            "roomNum": room,
            "rotY": 0,
        }
    }

    with open(os.path.join(dest, "2ship2harkinian.json"), "w", encoding="utf-8") as handle:
        json.dump(config, handle, indent=4)

    for archive in ("2ship.o2r", "mm.o2r"):
        source = os.path.join(repo, archive)
        if not os.path.exists(source):
            raise SystemExit("missing %s in the repository root" % source)
        link = os.path.join(dest, archive)
        if not os.path.exists(link):
            os.symlink(source, link)

    imgui = os.path.join(repo, "imgui.ini")
    if os.path.exists(imgui):
        shutil.copyfile(imgui, os.path.join(dest, "imgui.ini"))

    os.makedirs(os.path.join(dest, "mods"), exist_ok=True)
    os.makedirs(os.path.join(dest, "presets"), exist_ok=True)


def read_game_log(home):
    log_dir = os.path.join(home, "logs")
    if not os.path.isdir(log_dir):
        return ""
    parts = []
    for entry in sorted(os.listdir(log_dir)):
        if entry.endswith(".log"):
            with open(os.path.join(log_dir, entry), "r", encoding="utf-8", errors="replace") as handle:
                parts.append(handle.read())
    return "".join(parts)


def start_game(args, home, env, log, index):
    """Starts one game in a process group of its own. With --headless it gets an
    invisible screen from cage."""
    env = dict(env, SHIP_HOME=home)
    command = [args.game]
    if args.headless:
        runtime = os.path.join(os.path.dirname(home), "wl-%d" % index)
        os.makedirs(runtime, mode=0o700, exist_ok=True)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env.update(XDG_RUNTIME_DIR=runtime, WLR_BACKENDS="headless", WLR_LIBINPUT_NO_DEVICES="1",
                   SDL_VIDEODRIVER="wayland")
        command = ["cage", "--"] + command
    return subprocess.Popen(command, env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)


def signal_game(process, number):
    """Reaches the game inside cage too."""
    if os.name == "nt":
        process.send_signal(number)
        return
    try:
        os.killpg(process.pid, number)
    except ProcessLookupError:
        pass


def run_case(args, repo, name, make_rewriter, beta_wait, server_port, proxy_port, entrance, pos=(0.0, 0.0, 0.0),
             alpha_cvars=None, beta_cvars=None, beta_pos=None, ready=None, room=0, clock=None):
    """Runs one case and returns (beta log text, proxy). `clock` is the day and the time of the room."""
    print("\n== %s ==" % name, flush=True)
    home_root = tempfile.mkdtemp(prefix="mmo_test_")
    home_a = os.path.join(home_root, "alpha")
    home_b = os.path.join(home_root, "beta")
    prepare_home(repo, args.template, home_a, "Alpha", proxy_port, entrance, pos, alpha_cvars, room)
    prepare_home(
        repo,
        args.template,
        home_b,
        "Beta",
        proxy_port,
        entrance,
        beta_pos if beta_pos is not None else pos,
        beta_cvars,
        room,
    )

    env = dict(os.environ)
    env.setdefault("DISPLAY", args.display)
    env.setdefault("WAYLAND_DISPLAY", args.wayland_display)

    proxy = Proxy(proxy_port, server_port)
    proxy.rewrite = make_rewriter(proxy) if make_rewriter is not None else None
    processes = []
    proxy.processes = processes  # server, Alpha, Beta
    logs = []

    try:
        server_log = open(os.path.join(home_root, "server.log"), "w", encoding="utf-8")
        logs.append(server_log)
        # A fresh state file per case, so a clock from an earlier case cannot
        # change the result.
        state_path = os.path.join(home_root, "server_state.json")
        if clock is not None:
            with open(state_path, "w", encoding="utf-8") as handle:
                json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": clock[0], "time": clock[1]}}},
                          handle)
        processes.append(
            subprocess.Popen(
                [args.server, "tls=0", "profiles=0", "--port", str(server_port), "--state", state_path],
                stdout=server_log,
                stderr=subprocess.STDOUT,
            )
        )

        proxy.start()
        time.sleep(2)

        alpha_log = open(os.path.join(home_root, "alpha.log"), "w", encoding="utf-8")
        logs.append(alpha_log)
        processes.append(start_game(args, home_a, env, alpha_log, 0))

        time.sleep(args.start_delay)

        beta_log = open(os.path.join(home_root, "beta.log"), "w", encoding="utf-8")
        logs.append(beta_log)
        processes.append(start_game(args, home_b, env, beta_log, 1))

        if ready is None:
            print("  waiting %d s for both clients" % beta_wait, flush=True)
            time.sleep(beta_wait)
        else:
            deadline = time.monotonic() + beta_wait
            while not ready(read_game_log(home_a), read_game_log(home_b)):
                if time.monotonic() >= deadline or any(proc.poll() is not None for proc in processes):
                    print("  stopped waiting before both clients finished", flush=True)
                    break
                time.sleep(0.5)

        for process in processes:
            if process.poll() not in (None, 0):
                print(
                    "  warning: %s exited with %s" % (os.path.basename(process.args[0]), process.returncode),
                    flush=True,
                )

        text = read_game_log(home_b)
        proxy.beta_text = text
        proxy.alpha_text = read_game_log(home_a)
        if args.keep:
            for name in ("beta.log", "alpha.log", "server.log"):
                source = os.path.join(home_root, name)
                if os.path.exists(source):
                    shutil.copyfile(source, os.path.join(tempfile.gettempdir(), "mmo_" + name))
            with open(os.path.join(tempfile.gettempdir(), "mmo_beta_game.log"), "w", encoding="utf-8") as handle:
                handle.write(text)
            with open(os.path.join(tempfile.gettempdir(), "mmo_alpha_game.log"), "w", encoding="utf-8") as handle:
                handle.write(proxy.alpha_text)
    finally:
        for process in processes[1:]:
            if process.poll() is None:
                if os.name != "nt":
                    signal_game(process, signal.SIGCONT)  # a stopped game cannot end
                signal_game(process, signal.SIGTERM)
        if processes and processes[0].poll() is None:
            processes[0].terminate()
        time.sleep(2)
        if os.name != "nt":
            for process in processes[1:]:
                signal_game(process, signal.SIGKILL)
        for process in processes:
            if process.poll() is None:
                process.kill()
        proxy.stop()
        for handle in logs:
            handle.close()
        shutil.rmtree(home_root, ignore_errors=True)

    return text, proxy


def run_stable(args, repo):
    return run_case(
        args,
        repo,
        "stable match",
        StableMatchRewriter,
        args.stable_wait,
        args.server_port,
        args.proxy_port,
        TWO_CLIENTS_ENTRANCE,
    )


def run_clock(args, repo):
    # Its own ports, so a port that a previous case still holds cannot stop it.
    # South Clock Town, because the server clock starts only there.
    return run_case(
        args,
        repo,
        "server clock",
        ServerClockRewriter,
        args.clock_wait,
        args.server_port + 10,
        args.proxy_port + 10,
        SOUTH_CLOCK_TOWN_ENTRANCE,
    )


class DeathRewriter:
    """Sets the health of client 1's enemies to 1, so the follower shows it."""

    def __init__(self, proxy):
        self.proxy = proxy
        self.noted = False

    def __call__(self, pkt):
        if pkt.get("type") != "ENEMY_UPDATE" or pkt.get("clientId") != 1:
            return pkt

        changed = 0
        enemies = pkt.get("enemies") or []
        enemies.sort(key=lambda row: row[0] != DEKUBABA_ID)
        for entry in enemies:
            if len(entry) > 22:
                entry[22] = 1
                changed += 1

        if changed and not self.noted:
            self.noted = True
            self.proxy.note("health set to 1 on %d enemies" % changed)
        return pkt


def run_enemy(args, repo):
    return run_case(
        args,
        repo,
        "enemy sync",
        EnemyRewriter,
        args.enemy_wait,
        args.server_port + 20,
        args.proxy_port + 20,
        args.entrance or ENEMY_ENTRANCE,
        args.pos or ENEMY_POS,
    )


def run_death(args, repo):
    # The authority kills its enemies through the debug CVar. The follower must
    # get the health and then the death through the server.
    return run_case(
        args,
        repo,
        "enemy death",
        DeathRewriter,
        args.death_wait,
        args.server_port + 30,
        args.proxy_port + 30,
        args.entrance or ENEMY_ENTRANCE,
        args.pos or ENEMY_POS,
        {"DebugKillEnemies": 1},
    )


class WorldClient:
    """A player without a game. It speaks the wire protocol of the server."""

    def __init__(self, port, name, scene, room="default", game_room=0, requested_id=0, session="",
                 handshake=None):
        self.name = name
        self.cycle = 0
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.inflater = new_inflater()
        self.state = {
            "name": name,
            "version": PROTOCOL_VERSION,
            "isSaveLoaded": True,
            "sceneNum": scene,
            "roomNum": game_room,
        }
        self.send({"type": "HANDSHAKE", "room": room, "clientId": requested_id, "session": session,
                   "state": self.state, **(handshake or {})})
        self.room_info = self.expect("ROOM_INFO") or {}
        roster = self.expect("ALL_CLIENT_STATE") or {}
        self.client_id = next((entry["clientId"] for entry in roster.get("state", []) if entry.get("self")), None)

    def send(self, packet):
        data = json.dumps(packet).encode()
        self.sock.sendall(struct.pack("<I", len(data)) + data)

    def send_world(self, packet):
        self.send(dict(packet, cycle=self.cycle))

    def expect(self, kind, wait=3.0):
        """Returns the next packet of this type, or of one of these types, or None."""
        kinds = (kind,) if isinstance(kind, str) else kind
        deadline = time.time() + wait
        while time.time() < deadline:
            self.sock.settimeout(max(0.05, deadline - time.time()))
            try:
                body = recv_frame(self.sock, self.inflater)
                if body is None:
                    return None
            except (socket.timeout, OSError):
                return None
            packet = json.loads(body)
            if packet.get("type") in kinds:
                return packet
        return None

    def load_world(self):
        self.send({"type": "WORLD_STATE_REQUEST"})
        world = self.expect("WORLD_STATE") or {}
        self.cycle = world.get("cycle", -1)
        return world

    def flag(self, word, bit, keep=False, on=True, dungeon=-1):
        change = {"scene": WORLD_SCENE, "word": word, "bit": bit, "on": on, "keep": keep, "dungeon": dungeon}
        self.send_world({"type": "WORLD_FLAG", "changes": [change]})

    def item(self, key, item, keep=False):
        self.send_world({"type": "WORLD_ITEM", "key": key, "item": item, "keep": keep, "scene": WORLD_SCENE})

    def event(self, byte, bit, keep=False):
        change = {"scene": byte, "word": 6, "bit": bit, "on": True, "keep": keep, "dungeon": -1}
        self.send_world({"type": "WORLD_FLAG", "changes": [change]})

    def progress(self, scene, word, bit, keep):
        change = {"scene": scene, "word": word, "bit": bit, "on": True, "keep": keep, "dungeon": -1}
        self.send_world({"type": "WORLD_FLAG", "changes": [change]})

    def trade(self, slot, item):
        self.send_world({"type": "WORLD_TRADE", "slot": slot, "item": item})

    def egg(self, count, add=True):
        self.send_world({"type": "WORLD_EGG", "count": count, "add": add})

    def clock(self, day, clock_time=0x6000, scene=None):
        self.send(
            {
                "type": "TIME_STATE",
                "paused": False,
                "isSaveLoaded": True,
                "sceneNum": WORLD_SCENE if scene is None else scene,
                "day": day,
                "time": clock_time,
            }
        )

    def close(self):
        self.sock.close()


PROTOCOL_VERSION = "MMO000010"
WORLD_SCENE = 27  # Woodfall Temple
ITEM_MASK_BUNNY = 0x39
SOUTH_CLOCK_TOWN = 0x6F
EAST_CLOCK_TOWN = 0x6C
# The intro: the Lost Woods, the tunnel before Clock Town, the clock tower.
LOST_WOODS = 0x65
OPENING_DUNGEON = 0x1A
CLOCK_TOWER_INTERIOR = 0x63


def valid_codes(codes):
    """The rules of the game for the codes of a save."""
    lottery = codes.get("lottery", [])
    spiders = codes.get("spiders", [])
    bombers = codes.get("bombers", [])
    return (
        len(lottery) == 9
        and all(0 <= n <= 9 for n in lottery)
        and len(spiders) == 6
        and all(0 <= n <= 3 for n in spiders)
        and all(a != b for a, b in zip(spiders, spiders[1:]))
        and sorted(bombers) == [1, 2, 3, 4, 5]
    )


def world_flags(world, part="scenes"):
    return sorted(key for key, entry in world.get(part, {}).get(str(WORLD_SCENE), {}).items() if entry.get("on"))


def run_world(args):
    print("\n== shared world ==", flush=True)
    port = args.server_port + 40
    home = tempfile.mkdtemp(prefix="mmo_test_")
    state_path = os.path.join(home, "server_state.json")
    results = []
    clients = []
    server = None

    def check(ok, message):
        results.append((bool(ok), message))

    def start_server():
        process = subprocess.Popen(
            [args.server, "tls=0", "profiles=0", "--port", str(port), "--state", state_path],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.STDOUT,
        )
        # Wait until it listens. A server run through Wine takes some seconds.
        deadline = time.time() + 30
        while time.time() < deadline and process.poll() is None:
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.5).close()
                break
            except OSError:
                time.sleep(0.2)
        # The probe was a client of its own. Let the server drop it.
        time.sleep(0.5)
        return process

    def stop_server(process):
        process.terminate()
        process.wait(timeout=10)

    def join(name, scene=WORLD_SCENE, room="default"):
        client = WorldClient(port, name, scene, room)
        clients.append(client)
        return client

    def put_clock(day, clock_time):
        with open(state_path, "r", encoding="utf-8") as handle:
            state = json.load(handle)
        state["rooms"]["default"].update(visited=True, day=day, time=clock_time)
        with open(state_path, "w", encoding="utf-8") as handle:
            json.dump(state, handle)

    try:
        with open(state_path, "w", encoding="utf-8") as handle:
            json.dump(
                {
                    "version": 1,
                    "rooms": {"default": {"visited": True, "day": 1, "time": 0x6000}, "stuck": {"visited": True}},
                },
                handle,
            )
        server = start_server()
        alpha = join("Alpha")
        beta = join("Beta")
        save_id = alpha.room_info.get("saveId", "")
        check(
            len(save_id) == 32 and all(c in "0123456789abcdef" for c in save_id)
            and beta.room_info.get("saveId") == save_id,
            "the room has one id for its save slots: %s" % save_id,
        )
        other = join("Other", room="other")
        check(other.room_info.get("saveId") not in ("", save_id), "another room has other save slots")
        other.close()
        codes = alpha.load_world().get("codes", {})
        check(valid_codes(codes), "the room drew its codes: %s" % codes)
        check(beta.load_world().get("codes") == codes, "both players get the same codes")

        # The intro does not start the clock: the player is on day 0 there,
        # and not in South Clock Town. Nor does a day in another scene.
        intro = join("Intro", scene=LOST_WOODS, room="newsave")
        intro.expect("WORLD_TIME", 0.5)
        for scene, day in ((LOST_WOODS, 0), (OPENING_DUNGEON, 0), (CLOCK_TOWER_INTERIOR, 0), (CLOCK_TOWER_INTERIOR, 1),
                           (EAST_CLOCK_TOWN, 1)):
            intro.clock(day, 0x3FFF if day == 0 else 0x4010, scene=scene)
        check(intro.expect("WORLD_TIME", 1.5) is None, "the intro and the other scenes do not start the clock")
        intro.close()

        # A new save comes out of the clock tower on day 0 at 5:59. The room
        # clock waits for the first dawn, then starts. A room that an older
        # server gave up on (visited, no clock) starts too.
        for room in ("newsave", "stuck"):
            first = join("Clock-" + room, scene=SOUTH_CLOCK_TOWN, room=room)
            first.expect("WORLD_TIME", 0.5)
            first.clock(0, 0x3FFF, scene=SOUTH_CLOCK_TOWN)
            if room == "newsave":
                check(first.expect("WORLD_TIME", 1.0) is None, "day 0 before the first dawn does not start the clock")
            # The server owns the time. A player on another day or hour only
            # starts the clock; the room starts at the dawn of the first day.
            reported = (1, 0x4010) if room == "newsave" else (2, 0x8000)
            first.clock(reported[0], reported[1], scene=SOUTH_CLOCK_TOWN)
            started = first.expect("WORLD_TIME", 2.0) or {}
            check(
                started.get("day") == 1 and 0x4000 <= started.get("time", -1) < 0x4100,
                "room '%s': a player on day %d %#06x started the clock at the server's first dawn: %s"
                % (room, reported[0], reported[1], started),
            )
            later = join("Later-" + room, scene=SOUTH_CLOCK_TOWN, room=room)
            given = later.expect("WORLD_TIME", 2.0) or {}
            check(given.get("day") == 1, "room '%s': a player who loads later gets the room's day" % room)
            first.close()
            later.close()

        # Flags, doors and chests
        alpha.flag(0, 17, dungeon=0)
        packet = beta.expect("WORLD_FLAG") or {}
        check([c["bit"] for c in packet.get("changes", [])] == [17], "Beta got the door that Alpha unlocked")
        beta.flag(0, 17, dungeon=0)
        check(alpha.expect("WORLD_FLAG", 1.0) is None, "the same door does not use a second key")
        alpha.flag(0, 22, keep=True)
        alpha.flag(4, 1)
        beta.expect("WORLD_FLAG")
        check(beta.expect("WORLD_FLAG") is not None, "Beta got the temporary switch")

        alpha.item("f:27:2:5", 0x41, keep=True)
        check((beta.expect("WORLD_ITEM") or {}).get("item") == 0x41, "Beta got the item of the chest")
        beta.item("f:27:2:5", 0x41, keep=True)
        check(alpha.expect("WORLD_ITEM", 1.0) is None, "the same chest does not give a second item")
        alpha.item("g:27:40", 40)
        beta.expect("WORLD_ITEM")
        alpha.send_world({"type": "WORLD_ITEM_SHOWN", "key": "f:27:2:5"})
        check((beta.expect("WORLD_ITEM_SHOWN") or {}).get("key") == "f:27:2:5", "Beta knows when Alpha shows the item")

        alpha.send_world({"type": "WORLD_TORCH", "scene": WORLD_SCENE, "key": "1", "ms": -1})
        alpha.send_world({"type": "WORLD_TORCH", "scene": WORLD_SCENE, "key": "2", "ms": 600})
        check(beta.expect("WORLD_TORCH") is not None, "Beta got the torch")
        time.sleep(1)

        # Quest items that go to a character
        alpha.trade(0, 0x29)
        packet = beta.expect("WORLD_TRADE") or {}
        check((packet.get("slot"), packet.get("item")) == (0, 0x29), "Beta got the deed that Alpha traded for")
        beta.trade(0, 0x29)
        check(alpha.expect("WORLD_TRADE", 1.0) is None, "the same deed is not sent back")
        alpha.trade(2, 0x2F)
        beta.expect("WORLD_TRADE")
        alpha.trade(2, 255)
        check((beta.expect("WORLD_TRADE") or {}).get("item") == 255, "Beta lost the letter that Alpha handed over")
        alpha.trade(3, 0x29)
        check(beta.expect("WORLD_TRADE", 1.0) is None, "the server refuses a wrong slot")
        # Lulu's eggs: every player's eggs go into the one tank of the lab.
        check(alpha.load_world().get("eggs") is None, "the tank of a new room has no count")
        alpha.egg(2, add=False)  # Alpha comes with two eggs in the tank
        check((alpha.expect("WORLD_EGG") or {}).get("count") == 2, "Alpha's two eggs are the room's")
        check((beta.expect("WORLD_EGG") or {}).get("count") == 2, "Beta's tank has them too")
        beta.egg(3)  # Beta puts one in: 3 on Beta's machine
        check((beta.expect("WORLD_EGG") or {}).get("count") == 3, "Beta's egg counts")
        check((alpha.expect("WORLD_EGG") or {}).get("count") == 3, "Alpha sees Beta's egg")
        alpha.egg(4)
        beta.egg(4)  # both at once: each machine had 3
        counts = [(alpha.expect("WORLD_EGG") or {}).get("count") for _ in range(2)]
        check(counts == [4, 5], "two eggs at the same time both count: %s" % counts)
        for _ in range(2):
            beta.expect("WORLD_EGG")
        alpha.egg(6)
        alpha.egg(7)
        alpha.egg(7)
        counts = [(beta.expect("WORLD_EGG") or {}).get("count") for _ in range(3)]
        check(counts == [6, 7, 7], "the tank holds seven eggs: %s" % counts)
        alpha.egg(9)
        check(beta.expect("WORLD_EGG", 1.0) is None, "the server refuses a wrong count")
        while alpha.expect("WORLD_EGG", 0.5) is not None:
            pass

        # Jim sends his Bombers off: the others hear of it, with where he stands.
        alpha.send_world({"type": "WORLD_BOMBERS_START", "scene": 0x6E, "pos": [1.0, 2.0, 3.0]})
        start = beta.expect("WORLD_BOMBERS_START") or {}
        check(start.get("scene") == 0x6E and start.get("pos") == [1.0, 2.0, 3.0] and start.get("clientId"),
              "Beta hears that Alpha started the game of the Bombers (%s)" % start)
        check(alpha.expect("WORLD_BOMBERS_START", 0.5) is None, "Alpha does not get its own start back")
        # A hidden Bomber: the first player who reaches it catches it.
        alpha.send_world({"type": "WORLD_BOMBER_CATCH", "number": 2, "bit": 2, "keep": False})
        answer = alpha.expect("WORLD_BOMBER_ANSWER") or {}
        check(answer.get("number") == 2 and answer.get("ok") is True, "Alpha catches Bomber 3 (%s)" % answer)
        packet = beta.expect("WORLD_FLAG") or {}
        check([(c["scene"], c["word"], c["bit"]) for c in packet.get("changes", [])] == [(11, 6, 2)],
              "Beta sees Bomber 3 caught at once (%s)" % packet)
        beta.send_world({"type": "WORLD_BOMBER_CATCH", "number": 2, "bit": 2, "keep": False})
        answer = beta.expect("WORLD_BOMBER_ANSWER") or {}
        check(answer.get("ok") is False, "Beta, who comes later, does not catch Bomber 3 again")
        check(alpha.expect("WORLD_FLAG", 1.0) is None, "and Alpha hears nothing of it")
        alpha.event(11, 2)
        check(beta.expect("WORLD_FLAG", 1.0) is None, "Alpha's own flag of the catch is not sent twice")
        alpha.event(17, 7)
        alpha.event(84, 4, keep=True)
        check(beta.expect("WORLD_FLAG") is not None, "Beta knows that the scrub gave the deed")

        # Owl statues (word 9), the map (10) and the floors of a temple (11)
        while beta.expect("WORLD_FLAG", 0.5) is not None:
            pass
        alpha.progress(0, 9, 3, keep=True)
        alpha.progress(7, 10, 5, keep=True)
        alpha.progress(16, 11, 1, keep=False)
        words = []
        for _ in range(3):
            words += [c["word"] for c in (beta.expect("WORLD_FLAG") or {}).get("changes", [])]
        check(sorted(words) == [9, 10, 11], "Beta got the owl statue, the map and the floor: %s" % words)
        alpha.progress(16, 7, 2, keep=False)
        alpha.progress(16, 8, 2, keep=False)
        check(beta.expect("WORLD_FLAG", 1.0) is None, "the server refuses a collectible and the word for no flag")

        late = join("Late")
        world = late.load_world()
        check(world.get("codes") == codes, "a late player gets the codes of the room")
        check(world.get("trades") == {"0": 0x29, "2": 255}, "a late player gets the traded items")
        check(world.get("eggs") == 7, "a late player gets the eggs of the tank")
        check("6:7" in world.get("scenes", {}).get("17", {}), "a late player knows about the scrub")
        check(
            "9:3" in world["scenes"].get("0", {}) and "10:5" in world["scenes"].get("7", {})
            and "11:1" in world["scenes"].get("16", {}),
            "a late player gets the owl statue, the map and the floor",
        )
        check(not world.get("temp", {}).get("16"), "the owl statue, the map and the floor are not temporary")
        check(world_flags(world) == ["0:17", "0:22"], "a late player gets the flags: %s" % world_flags(world))
        check(world_flags(world, "temp") == ["4:1"], "a late player gets the temporary switch")
        check(sorted(world.get("items", {})) == ["f:27:2:5", "g:27:40"], "a late player gets the items")
        check(
            world.get("torches", {}).get(str(WORLD_SCENE)) == {"1": -1},
            "a late player gets the lit torch and not the one that went out",
        )
        late.close()
        time.sleep(0.5)

        # Song of Time
        alpha.send({"type": "SOT_REQUEST"})
        beta.expect("SOT_PROMPT")
        alpha.send({"type": "SOT_VOTE", "agree": True})
        beta.send({"type": "SOT_VOTE", "agree": True})
        check(alpha.expect("SOT_RESET") is not None, "the Song of Time starts a new cycle")
        alpha.flag(0, 3)  # still has the number of the old cycle
        world = alpha.load_world()
        check(world.get("cycle") == 2, "the cycle number went up")
        check(world_flags(world) == ["0:22"], "only the lasting flags are left: %s" % world_flags(world))
        check(
            world.get("trades") == {} and not world["scenes"].get("17") and world["scenes"].get("84"),
            "the trades start over, the lasting quest flag stays",
        )
        check(not world.get("temp") and not world.get("torches"), "temporary switches and torches are reset")
        check(world.get("eggs") is None, "the Song of Time empties the tank")
        check(
            "9:3" in world["scenes"].get("0", {}) and "10:5" in world["scenes"].get("7", {})
            and not world["scenes"].get("16"),
            "the owl statue and the map stay, the floors of the temple are reset",
        )
        check(sorted(world.get("items", {})) == ["f:27:2:5"], "only the lasting items are left")
        check(world.get("codes") == codes, "the codes stay after the Song of Time")

        # A restart keeps the world
        alpha.flag(0, 23, keep=True)
        alpha.item("g:27:107", 107, keep=True)
        alpha.trade(0, 0x28)
        alpha.egg(1)
        alpha.expect("WORLD_EGG")
        time.sleep(0.5)
        for client in clients:
            client.close()
        stop_server(server)
        put_clock(3, 0x3F80)
        server = start_server()
        alpha = join("Alpha")
        world = alpha.load_world()
        check(world_flags(world) == ["0:22", "0:23"], "a restart keeps the flags: %s" % world_flags(world))
        check(len(world.get("items", {})) == 2 and world.get("cycle") == 2, "a restart keeps the items and the cycle")
        check(world.get("trades") == {"0": 0x28}, "a restart keeps the traded items")
        check(world.get("eggs") == 1, "a restart keeps the eggs of the tank")
        check(world.get("codes") == codes, "a restart keeps the codes")
        check(alpha.room_info.get("saveId") == save_id, "a restart keeps the id of the save slots")

        # Moon crash: the clock runs to day 4, then the player is back on day 1
        alpha.clock(3, 0x3F80)
        deadline = time.time() + 30.0
        day = 3
        while day < 4 and time.time() < deadline:
            day = (alpha.expect("WORLD_TIME") or {}).get("day", day)
            alpha.clock(min(day, 3), 0x3F80)
        check(day == 4, "the moon falls after the third night")
        alpha.clock(1)
        world = alpha.load_world()
        check(world.get("cycle") == 3, "the moon crash starts a new cycle")
        check(world_flags(world) == ["0:22"], "the flags since the last song are gone: %s" % world_flags(world))
        check(sorted(world.get("items", {})) == ["f:27:2:5"], "the items since the last song are gone")

        # The scene starts over when the last player leaves
        alpha.flag(4, 1)
        alpha.send({"type": "UPDATE_CLIENT_STATE", "state": dict(alpha.state, sceneNum=45)})
        world = alpha.load_world()
        check(not world_flags(world, "temp"), "an empty scene forgets its temporary switches")
    finally:
        for client in clients:
            client.close()
        if server is not None and server.poll() is None:
            stop_server(server)
        shutil.rmtree(home, ignore_errors=True)
    return results


SPAWN_DELAY = 12.0
SPAWN_OFFSET_X = 900.0
SPAWN_RE = re.compile(
    r"Enemy spawn: client (\d+) id (-?\d+) at \((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\)"
)


def run_songs(args):
    """The three songs of time through the vote of the server, with two players
    without a game: the Song of Double Time by day and by night, a refusal, the
    dance of Pierre and his dig, the Inverted Song of Time there and back, and the
    Song of Time, which also ends the slow time. A player without a save does not
    hold up a vote."""
    print("\n== time songs ==", flush=True)
    port = args.server_port + 60
    home = tempfile.mkdtemp(prefix="mmo_test_")
    state_path = os.path.join(home, "server_state.json")
    results = []
    clients = []
    server = None

    def check(ok, message):
        results.append((bool(ok), message))

    def last_clock(client, wait=1.5):
        """The newest WORLD_TIME that comes within the wait."""
        newest = None
        deadline = time.time() + wait
        while time.time() < deadline:
            packet = client.expect("WORLD_TIME", max(0.05, deadline - time.time()))
            if packet is None:
                break
            newest = packet
        return newest or {}

    def vote(kind, answers):
        """Alpha plays the song and agrees. Beta answers. Returns what each got."""
        alpha.send({"type": kind + "_REQUEST"})
        prompt = beta.expect(kind + "_PROMPT")
        own = alpha.expect(kind + "_PROMPT", 0.5)
        alpha.send({"type": kind + "_VOTE", "agree": True})
        beta.send({"type": kind + "_VOTE", "agree": answers})
        return prompt, own

    def run_clock():
        # The clock runs only while a loaded player is not paused.
        for client in (alpha, beta):
            client.send({"type": "TIME_STATE", "paused": False, "isSaveLoaded": True, "sceneNum": WORLD_SCENE})

    try:
        # Day 1 at 9:00, well before the night.
        with open(state_path, "w", encoding="utf-8") as handle:
            json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": 1, "time": 0x6000}}}, handle)
        server = subprocess.Popen(
            [args.server, "tls=0", "profiles=0", "--port", str(port), "--state", state_path],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.STDOUT,
        )
        deadline = time.time() + 30
        while time.time() < deadline and server.poll() is None:
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.5).close()
                break
            except OSError:
                time.sleep(0.2)
        time.sleep(0.5)

        alpha = WorldClient(port, "Alpha", WORLD_SCENE)
        beta = WorldClient(port, "Beta", WORLD_SCENE)
        clients += [alpha, beta]
        # A third player at the file select: no save, so no vote.
        idle = WorldClient(port, "Idle", WORLD_SCENE)
        idle.state["isSaveLoaded"] = False
        idle.send({"type": "UPDATE_CLIENT_STATE", "state": idle.state})
        clients.append(idle)
        time.sleep(0.5)
        run_clock()
        last_clock(alpha, 1.0)
        last_clock(beta, 0.2)

        # Song of Double Time by day: to 18:00 of the same day.
        prompt, own = vote("SDT", True)
        check(prompt is not None, "Beta is asked about Alpha's Song of Double Time")
        check(own is None, "Alpha, who played it, is not asked again")
        check(idle.expect("SDT_PROMPT", 0.5) is None, "the player without a save is not asked")
        applied = [client.expect("SDT_APPLY") for client in (alpha, beta)]
        check(all(a is not None and a.get("time") == 0xC000 for a in applied),
              "both get the Song of Double Time to 18:00 (%s)" % [a and a.get("time") for a in applied])
        clock = last_clock(beta)
        check(clock.get("day") == 1 and 0xC000 <= clock.get("time", 0) < 0xC100,
              "the room clock is at the night of day 1 (day %s, 0x%04X)" % (clock.get("day"), clock.get("time", 0)))

        # Song of Double Time by night: to 6:00 of the next day.
        vote("SDT", True)
        applied = [client.expect("SDT_APPLY") for client in (alpha, beta)]
        check(all(a is not None and a.get("time") == 0x4000 for a in applied),
              "both get the Song of Double Time to 6:00 (%s)" % [a and a.get("time") for a in applied])
        clock = last_clock(beta)
        check(clock.get("day") == 2 and 0x4000 <= clock.get("time", 0) < 0x4100,
              "the room clock is at the dawn of day 2 (day %s, 0x%04X)" % (clock.get("day"), clock.get("time", 0)))

        # A refusal stops the song for everybody.
        vote("SDT", False)
        cancels = [client.expect("SDT_CANCEL") for client in (alpha, beta)]
        check(all(cancels), "a no from Beta cancels the Song of Double Time for both")
        check(alpha.expect("SDT_APPLY", 1.0) is None, "and the clock does not move")
        check(last_clock(beta).get("day", 2) == 2, "the room stays on day 2")

        # Pierre's dance: only Alpha chooses. Beta answers by where it stands.
        pierre = {"type": "KAKASI_REQUEST", "sceneNum": WORLD_SCENE, "pos": [10.0, 0.0, -20.0]}
        alpha.send(pierre)
        prompt = beta.expect("KAKASI_PROMPT")
        check(prompt is not None and prompt.get("pos") == [10.0, 0.0, -20.0] and prompt.get("sceneNum") == WORLD_SCENE,
              "Beta is asked where Pierre stands (%s)" % prompt)
        check(alpha.expect("KAKASI_PROMPT", 0.5) is None, "Alpha, who talks to Pierre, is not asked")
        check(idle.expect("KAKASI_PROMPT", 0.5) is None, "the player without a save is not asked about Pierre")
        # A late answer to another vote does not count.
        beta.send({"type": "SDT_VOTE", "agree": False})
        check(alpha.expect("KAKASI_CANCEL", 0.5) is None, "an answer to another vote does not cancel Pierre's")
        beta.send({"type": "KAKASI_VOTE", "agree": True})
        applied = [client.expect("KAKASI_APPLY") for client in (alpha, beta)]
        check(all(a is not None and a.get("time") == 0xC000 for a in applied),
              "both dance with Pierre to 18:00 (%s)" % [a and a.get("time") for a in applied])
        clock = last_clock(beta)
        check(clock.get("day") == 2 and 0xC000 <= clock.get("time", 0) < 0xC100,
              "the room clock is at the night of day 2 (day %s, 0x%04X)" % (clock.get("day"), clock.get("time", 0)))

        # Beta is not near Pierre: nobody dances. A request right after a dance counts as part of it.
        time.sleep(2.1)
        alpha.send(pierre)
        beta.expect("KAKASI_PROMPT")
        beta.send({"type": "KAKASI_VOTE", "agree": False})
        cancels = [client.expect("KAKASI_CANCEL") for client in (alpha, beta)]
        check(all(cancels), "a player far from Pierre cancels the dance for both")
        check(alpha.expect("KAKASI_APPLY", 1.0) is None, "and the clock does not move for Pierre")

        # The third night: Pierre digs away. The others only hear of it.
        alpha.send({"type": "KAKASI_DIG", "sceneNum": WORLD_SCENE, "pos": [10.0, 0.0, -20.0]})
        dig = beta.expect("KAKASI_DIG")
        check(dig is not None and dig.get("clientId") and dig.get("pos") == [10.0, 0.0, -20.0],
              "Beta sees Pierre dig away, with who and where (%s)" % dig)
        check(alpha.expect("KAKASI_DIG", 0.5) is None, "Alpha does not get its own dig back")
        check(alpha.expect("KAKASI_APPLY", 0.5) is None, "and the dig does not move the clock")

        # The Inverted Song of Time: a third of the speed, then back.
        def speed():
            """Clock units per real second, from two clocks three seconds apart."""
            run_clock()
            first = last_clock(beta, 1.0)
            start = time.time()
            time.sleep(3.0)
            second = last_clock(beta, 1.0)
            spent = time.time() - start
            if not first or not second:
                return 0.0
            return ((second["time"] - first["time"]) & 0xFFFF) / spent

        normal = speed()
        vote("IST", True)
        applied = [client.expect("IST_APPLY") for client in (alpha, beta)]
        check(all(applied), "both get the Inverted Song of Time")
        clock = last_clock(alpha)
        check(clock.get("timeSpeedOffset") == -2, "the room clock goes slow (offset %s)" % clock.get("timeSpeedOffset"))
        slow = speed()
        check(normal > 0 and 0.2 < slow / normal < 0.5,
              "it runs at a third of the speed (%.0f units a second, %.0f before)" % (slow, normal))
        vote("IST", True)
        [client.expect("IST_APPLY") for client in (alpha, beta)]
        clock = last_clock(alpha)
        check(clock.get("timeSpeedOffset") == 0, "a second Inverted Song of Time gives the normal speed back")

        # The Song of Time: day 1 at 6:00, at the normal speed.
        vote("IST", True)
        [client.expect("IST_APPLY") for client in (alpha, beta)]
        last_clock(alpha, 0.5)
        vote("SOT", True)
        resets = [client.expect("SOT_RESET") for client in (alpha, beta)]
        check(all(resets), "both get the Song of Time")
        clock = last_clock(beta)
        check(clock.get("day") == 1 and 0x4000 <= clock.get("time", 0) < 0x4100,
              "the room is back at the dawn of day 1 (day %s, 0x%04X)" % (clock.get("day"), clock.get("time", 0)))
        check(clock.get("timeSpeedOffset") == 0, "and the Song of Time ends the slow time")
    except Exception as error:  # noqa: BLE001 - a broken step is a failed check
        check(False, "the test ran to the end (%s)" % error)
    finally:
        for client in clients:
            client.close()
        if server is not None:
            server.terminate()
            server.wait(timeout=10)
        shutil.rmtree(home, ignore_errors=True)
    return results


class SpawnRewriter:
    """Adds one ENEMY_SPAWN packet from client 1 and watches client 2.

    The spawn point is beside the player of client 1, so the server must pass
    the packet to client 2. Client 2 then makes the enemy, which shows up in
    the log of its own game, without echoing the spawn.
    """

    def __init__(self, proxy):
        self.proxy = proxy
        self.start = None
        self.player_pos = None
        self.sent = False
        self.spawn_pos = None
        self.beta_spawns = 0

    def __call__(self, pkt):
        kind = pkt.get("type")

        if kind == "PLAYER_UPDATE" and pkt.get("clientId") == 1:
            self.player_pos = pkt.get("pos")
            if self.start is None:
                self.start = time.time()
            return pkt

        if kind == "ENEMY_SPAWN" and pkt.get("clientId") == 2:
            self.beta_spawns += 1
            if self.beta_spawns == 1:
                self.proxy.note("beta reported a spawn id=%s" % pkt.get("id"))
            return pkt

        if kind != "ENEMY_UPDATE" or pkt.get("clientId") != 1:
            return pkt

        if self.sent or self.player_pos is None or self.start is None:
            return pkt
        if (time.time() - self.start) < SPAWN_DELAY or len(self.player_pos) < 3:
            return pkt

        # Away from the Deku Babas that the scene already has.
        self.spawn_pos = [
            float(self.player_pos[0]) + SPAWN_OFFSET_X,
            float(self.player_pos[1]),
            float(self.player_pos[2]),
        ]
        spawn = {
            "type": "ENEMY_SPAWN",
            "clientId": 1,
            "sceneNum": pkt.get("sceneNum"),
            "roomNum": pkt.get("roomNum"),
            "id": DEKUBABA_ID,
            "params": 0,
            "home": self.spawn_pos,
            "pos": self.spawn_pos,
            "rot": [0, 0, 0],
            "health": 2,
        }
        self.sent = True
        self.proxy.note(
            "spawn added id=%d at (%.0f,%.0f,%.0f)" % ((DEKUBABA_ID,) + tuple(self.spawn_pos))
        )
        return [spawn, pkt]


def run_spawn(args, repo):
    return run_case(
        args,
        repo,
        "enemy spawn",
        SpawnRewriter,
        args.spawn_wait,
        args.server_port + 50,
        args.proxy_port + 50,
        args.entrance or ENEMY_ENTRANCE,
        args.pos or ENEMY_POS,
    )


def parse_spawn_lines(text):
    """Returns one dict per enemy spawn line of the follower log."""
    lines = []
    for line in text.splitlines():
        match = SPAWN_RE.search(line)
        if match is None:
            continue
        lines.append(
            {
                "client": int(match.group(1)),
                "id": int(match.group(2)),
                "x": float(match.group(3)),
                "y": float(match.group(4)),
                "z": float(match.group(5)),
            }
        )
    return lines


def check_enemy_spawn(rewriter, lines, relays, notes):
    results = []
    if rewriter is None or not rewriter.sent:
        return [(False, "the proxy did not add an enemy spawn")]

    results.append((bool(relays), "the server relayed %d spawn packets" % len(relays)))
    results.append(
        (
            bool(lines),
            "the follower made %d enemies from a spawn" % len(lines),
        )
    )
    near = [
        entry
        for entry in lines
        if entry["id"] == DEKUBABA_ID and abs(entry["x"] - rewriter.spawn_pos[0]) <= 100.0
    ]
    results.append(
        (
            bool(near),
            "the follower made the Deku Baba at x=%.0f" % rewriter.spawn_pos[0],
        )
    )
    results.append(
        (
            rewriter.beta_spawns == 0,
            "the follower did not echo spawns (%d packets)" % rewriter.beta_spawns,
        )
    )
    return results


def parse_sync_lines(text):
    """Returns one dict per NPC sync log line."""
    lines = []
    for line in text.splitlines():
        match = SYNC_RE.search(line)
        if match is None:
            continue
        seconds = int(match.group(1)) * 3600 + int(match.group(2)) * 60 + int(match.group(3))
        seconds += int(match.group(4)) / 1000.0
        entry = {
            "seconds": seconds,
            "matched": int(match.group(6)),
            "moved": int(match.group(7)),
            "skipped_far": int(match.group(8)),
            "skipped_home": int(match.group(9)),
            "clock": int(match.group(10), 16),
            "day": int(match.group(11)),
        }
        if match.group(12) is not None:
            entry.update(
                {
                    "id": int(match.group(12)),
                    "at_x": float(match.group(13)),
                    "target_x": float(match.group(14)),
                }
            )
        lines.append(entry)
    return lines


def check_stable_match(lines, notes):
    results = []
    shift = next((note for note in notes if note.startswith("shift id=")), None)
    if shift is None:
        return [(False, "the proxy did not shift an NPC entry")]

    values = dict(item.split("=") for item in shift.split()[1:])
    shifted_id = int(values["id"])
    own = [entry for entry in lines if entry.get("id") == shifted_id]
    results.append((bool(own), "matched the shifted NPC"))
    results.append((any(entry["skipped_home"] == 1 and entry["matched"] == 1 for entry in own),
                    "rejected the incorrect home and matched the real one"))
    results.append((any(entry["moved"] and abs(entry["at_x"] - entry["target_x"]) < 50 for entry in own),
                    "the NPC reached the shifted target"))
    return results


def parse_enemy_lines(text):
    """Returns one dict per enemy sync log line."""
    lines = []
    for line in text.splitlines():
        match = ENEMY_RE.search(line)
        if match is None:
            continue
        entry = {
            "matched": int(match.group(6)),
            "moved": int(match.group(7)),
            "skipped_far": int(match.group(8)),
            "skipped_home": int(match.group(9)),
        }
        if match.group(10) is not None:
            entry.update(
                {
                    "id": int(match.group(10)),
                    "home": float(match.group(11)),
                    "at_x": float(match.group(12)),
                    "target_x": float(match.group(15)),
                }
            )
        if match.group(18) is not None:
            entry["first"] = {
                "id": int(match.group(18)),
                "home": float(match.group(19)),
                "hp": int(match.group(20)),
                "at_x": float(match.group(21)),
                "target_x": float(match.group(24)),
            }
        lines.append(entry)
    return lines


def parse_death_lines(text):
    """Returns one dict per enemy death line of the follower log."""
    lines = []
    for line in text.splitlines():
        match = DEATH_RE.search(line)
        if match is None:
            continue
        lines.append(
            {
                "client": int(match.group(1)),
                "id": int(match.group(2)),
                "home": float(match.group(3)),
                "at_x": float(match.group(4)),
            }
        )
    return lines


def check_enemy_death(deaths, lines, enemy_lines, notes):
    results = []
    if not any(note.startswith("health set to 1") for note in notes):
        return [(False, "the proxy did not change an enemy health")]

    results.append((bool(deaths), "the server relayed %d enemy death packets" % len(deaths)))
    results.append((any(item[0] == DEKUBABA_ID for item in deaths), "a Deku Baba death was relayed"))
    results.append((bool(lines), "the follower killed %d enemies" % len(lines)))
    results.append((any(item["id"] == DEKUBABA_ID for item in lines), "the follower's Deku Baba died"))

    health = [
        entry["first"].get("hp") for entry in enemy_lines if entry.get("first", {}).get("id") == DEKUBABA_ID
    ]
    results.append(
        (
            any(value == 1 for value in health),
            "the follower took health 1 from the authority (seen: %s)" % health[:6],
        )
    )
    return results


def check_enemy_sync(lines, notes):
    """Returns (None, message) when the spot has no enemies to check."""
    results = []
    shift = next((note for note in notes if note.startswith("enemy shift")), None)
    if shift is None:
        return [(None, "no enemy was near the spawn, so nothing was sent (try --entrance)")]

    results.append((len(lines) >= 5, "follower logged %d enemy sync lines" % len(lines)))
    results.append((any(entry["matched"] >= 1 for entry in lines), "the follower matched enemies"))
    results.append((any(entry["moved"] >= 1 for entry in lines), "the follower moved an enemy"))

    with_target = [entry for entry in lines if "first" in entry]
    results.append((bool(with_target), "the follower reported an enemy position"))

    # The proxy moved the authority's Deku Babas by +150 on x. The follower now
    # matches an enemy by its spawn point, so the target of a line must be one
    # of the shifted spawn points, and the actor must reach it.
    wants = [x + ENEMY_SHIFT_X for x in DEKUBABA_HOME_X]
    observed = []
    for entry in lines:
        for item in (entry, entry.get("first")):
            if item is None or item.get("id") != DEKUBABA_ID:
                continue
            observed.append((item["target_x"], item["at_x"], item["home"]))

    close = [(target, at, home) for target, at, home in observed for want in wants if abs(target - want) <= 60.0]
    results.append(
        (
            bool(close),
            "the follower aimed at a shifted Deku Baba x (%s)"
            % ("; ".join("%.0f from home %.0f" % (item[0], item[2]) for item in close[:3]) or "no Deku Baba line"),
        )
    )
    reached = [item for item in close if abs(item[1] - item[0]) <= 60.0]
    results.append(
        (
            bool(reached),
            "a Deku Baba moved to its shifted target (%s)"
            % ("; ".join("home %.0f at %.0f to %.0f" % (item[2], item[1], item[0]) for item in reached[:2]) or "none"),
        )
    )
    return results


def check_server_clock(lines, notes, world_times):
    """Checks the ticking clock and the pause rule on the server."""
    results = []
    starts = {}
    for note in notes:
        if note.startswith("phase"):
            starts[note.split()[0]] = float(note.split("epoch=")[1])

    if len(starts) < 3:
        return [(False, "the proxy reached %d of 3 phases" % len(starts))]

    order = ["phase1", "phase2", "phase3"]
    bounds = [starts[name] for name in order] + [starts[order[-1]] + 1.0e9]

    def values(index):
        return [time_value for stamp, time_value, _ in world_times if bounds[index] <= stamp < bounds[index + 1]]

    phase1 = values(0)
    phase2 = values(1)
    phase3 = values(2)

    results.append((len(phase1) >= 5, "the server sent %d clock packets in phase 1" % len(phase1)))
    results.append(
        (
            bool(phase1) and max(phase1) - min(phase1) > 100,
            "the clock ticked with no client paused (%d units)" % ((max(phase1) - min(phase1)) if phase1 else 0),
        )
    )
    results.append(
        (
            bool(phase2) and max(phase2) - min(phase2) > 100,
            "the clock kept ticking with one client paused (%d units)"
            % ((max(phase2) - min(phase2)) if phase2 else 0),
        )
    )
    results.append(
        (
            bool(phase3) and max(phase3) - min(phase3) == 0,
            "the clock stopped when all clients paused (%s)"
            % ("%d to %d" % (min(phase3), max(phase3)) if phase3 else "no packet"),
        )
    )

    last_server = world_times[-1][1] if world_times else 0
    near = [entry for entry in lines if abs(entry["clock"] - last_server) <= CLOCK_TOLERANCE]
    results.append(
        (
            bool(lines) and bool(near),
            "the follower took the server clock (last server 0x%04X, %d of %d lines near it)"
            % (last_server, len(near), len(lines)),
        )
    )
    return results


def run_kill(args, repo):
    # The follower reports a lethal hit and the master confirms the death.
    return run_case(
        args,
        repo,
        "follower kill",
        None,
        args.death_wait,
        args.server_port + 60,
        args.proxy_port + 60,
        args.entrance or ENEMY_ENTRANCE,
        args.pos or ENEMY_POS,
        beta_cvars={"DebugKillEnemies": 1},
    )


def check_follower_kill(senders, alpha_text):
    return [
        (bool(senders) and set(senders) == {1}, "only the master confirmed deaths (%s)" % senders[:6]),
        ("Enemy hit: client 2 killed id" in alpha_text, "the master applied a lethal hit from the follower"),
    ]


def run_owner(args, repo):
    # Moving closer to the enemies must not transfer room authority.
    pos = args.pos or ENEMY_POS
    return run_case(
        args,
        repo,
        "nearest owner",
        None,
        args.death_wait,
        args.server_port + 70,
        args.proxy_port + 70,
        args.entrance or ENEMY_ENTRANCE,
        pos,
        beta_pos=(pos[0] + 1200.0, pos[1], pos[2]),
    )


def check_room_owner(alpha_text, beta_text):
    return [
        (any(line["matched"] for line in parse_enemy_lines(beta_text)), "guest follows the master's enemies"),
        ("Enemy sync: master 2" not in alpha_text, "master keeps authority over distant enemies"),
    ]


class DropGrassOwner:
    """Break the owner's connection once while the grass is running."""

    def __init__(self, proxy):
        self.dropped = False

    def __call__(self, packet):
        if not self.dropped and packet.get("grass") and packet["type"] == "PLAYER_UPDATE":
            if packet["grass"][0]["age"] >= 20:
                self.dropped = True
                return None
        return packet


class Takeover:
    """Freezes Alpha, the room master, as when its network or its machine stalls.

    Beta has to run the enemies in that time. When Alpha wakes up it follows Beta
    first: the proxy sets the health in Beta's packets to 1, so Alpha's own packets
    show if it took that state over before it became the master again.
    """

    FROZEN_SECONDS = 9
    HEALTH = 22  # its place in EnemyToJson

    def __init__(self):
        self.stopped = self.taken = self.woken = self.back = None
        self.before = {}
        self.after = {}
        self.sent = set()
        self.early = 0
        self.lock = threading.Lock()

    def attach(self, proxy):
        self.proxy = proxy
        return self

    def __call__(self, packet):
        if packet.get("type") != "ENEMY_UPDATE" or packet.get("carried") or not packet.get("enemies"):
            return packet
        with self.lock:
            # The spawn point names an enemy, see EnemyToJson.
            health = {(entry[0], entry[1], round(entry[2]), round(entry[4])): entry[self.HEALTH]
                      for entry in packet["enemies"]}
            if packet.get("clientId") == 1:
                if self.stopped is None:
                    self.before = health
                elif self.woken is not None and self.sent:
                    if self.back is None:
                        self.back = time.monotonic()
                        self.after = health
                elif self.woken is not None:
                    self.early += 1
            elif self.woken is not None and self.back is None:
                self.sent |= set(health)
                for entry in packet["enemies"]:
                    entry[self.HEALTH] = min(entry[self.HEALTH], 1)
        return packet

    def step(self, alpha_log, beta_log):
        now = time.monotonic()
        alpha = self.proxy.processes[1]
        if self.stopped is None:
            if any(health > 1 for health in self.before.values()) and "Enemy sync: master 1 matched" in beta_log:
                with self.lock:
                    self.stopped = now
                signal_game(alpha, signal.SIGSTOP)
        elif self.woken is None:
            if self.taken is None and "Enemy master is client 2" in beta_log.rpartition("Enemy master is client 1")[2]:
                self.taken = now
            if now - self.stopped >= self.FROZEN_SECONDS:
                with self.lock:
                    self.woken = now
                signal_game(alpha, signal.SIGCONT)
        return self.back is not None


def run_takeover(args):
    case = Takeover()
    _, proxy = run_case(
        args, args.repo, "frozen room master", case.attach, 60, args.server_port + 100, args.proxy_port + 100,
        args.entrance or ENEMY_ENTRANCE, args.pos or ENEMY_POS, ready=case.step,
    )
    yield case.stopped is not None, "both players shared the enemies before the freeze"
    waited = case.taken - case.stopped if case.taken else 99
    yield waited < 6.5, "Beta took the enemies over after %.1f s" % waited
    back = case.back - case.woken if case.back else 99
    yield 1 < back < 6, "Alpha followed for %.1f s, then took them back" % back
    yield case.early <= 2, "Alpha sent %d old enemy updates after it woke up" % case.early
    shared = [key for key in case.after if key in case.sent and case.before.get(key, 0) > 1]
    kept = sum(case.after[key] <= 1 for key in shared)
    yield bool(shared) and kept == len(shared), "Alpha went on with Beta's state for %d of %d enemies" % (kept, len(shared))
    yield "Notice: disconnected" not in proxy.alpha_text, "the freeze did not cost Alpha its connection"


def run_grass(args):
    # North Clock Town, 140 units south of the nine bushes.
    # DebugGrassTest bits: 1 cut, 2 observe, 4 start solo, 8 wear the mask,
    # 16 cut a moving bush, 32 spin through all nine, 64 reload the scene.
    def play(label, alpha, beta, rewrite=None, beta_pos=None):
        _, proxy = run_case(
            args, args.repo, "Keaton grass " + label, rewrite, 30,
            args.server_port + 80, args.proxy_port + 80, 0x6B << 9, (54.0, 240.0, -2324.0),
            {"DebugGrassTest": alpha}, {"DebugGrassTest": beta}, beta_pos,
            ready=lambda a, b: finished(a) and finished(b) and (not beta & 64 or b.count("Grass test frame 10 ") >= 2),
        )
        return proxy.alpha_text, proxy.beta_text

    def drops(text):
        return [int(n) for n in re.findall(r"Grass test collectible (\d+)", text)]

    def finished(text):
        return "active 1 live 0 " in text

    def running(text):
        return [tuple(map(int, point)) for point in re.findall(
            r"active 1 live 510 bush1 \((-?\d+),(-?\d+),(-?\d+)\)", text)]

    a, b = play("follower cuts first", 2 | 8, 1 | 8)
    for name, log in (("Alpha", a), ("Beta", b)):
        yield "Grass cut slot 0 by 2" in log and drops(log) == [0], name + " got one green rupee"
        yield log.count("Grass Keaton delay") == 1, name + " started Keaton's appearance once"
        yield finished(log), name + " saw the remaining grass disappear"
    left, right = running(a), running(b)
    # Samples are taken every ten frames. Allow a sample of timing skew.
    close = sum(any(sum((x - y) ** 2 for x, y in zip(p, q)) < 20 ** 2 for q in left) for p in right)
    yield len(set(right)) >= 5 and close >= len(right) * 0.75, "both clients followed the same moving bush"

    a, b = play("simultaneous hits and a moving target", 1, 1 | 16)
    yield drops(a) == drops(b) == [0, 0], "one drop per player per distinct bush"
    yield all("Grass cut slot 1 by 2" in log and "active 1 live 508 " in log for log in (a, b)), "moving hit agreed"

    a, b = play("spin attacks", 2, 32)
    yield drops(a) == drops(b) == [0] * 8 + [2], "each player got eight green rupees and one red"

    a, b = play("late join", 1 | 4, 2)
    yield drops(a) == [0] and not drops(b) and finished(b), "a late join caught up without replaying the reward"

    a, b = play("distance", 1, 2, beta_pos=(54.0, 240.0, -1644.0))
    yield drops(a) == [0] and not drops(b) and "Grass cut slot 0 by 1 drop 0" in b and finished(b), (
        "a distant player saw the cut without a reward"
    )

    a, b = play("scene re-entry", 1, 2 | 64)
    after = b.partition("Grass test reloading scene")[2]
    yield drops(b) == [0] and "Grass test frame 10 " in after and finished(after), "re-entry restored the patch once"

    a, b = play("owner disconnect", 1, 2, DropGrassOwner)
    yield "Grass owner 2" in b and drops(b) == [0] and finished(b), "the other player took over the running grass"
    after = a.partition("Notice: reconnected")[2]
    yield finished(after) and "Grass owner 1" not in after, "the returning player followed the new owner"


class HeartRewriter:
    """Exercise simultaneous pickups and a disconnect before the shared animation."""

    def __init__(self, proxy, scenario):
        self.proxy = proxy
        self.scenario = scenario
        self.drop_at = None

    def __call__(self, packet):
        # North Clock Town, collectible word, boss reward bit.
        if packet.get("key") == "f:110:7:31":
            if packet["type"] == "WORLD_ITEM":
                self.proxy.notes.append(("collector", packet["clientId"]))
                if self.scenario == "simultaneous":
                    # Both clients must be able to accept their own offer before
                    # either sees the other's message.
                    time.sleep(0.6)
                if self.scenario == "reconnect":
                    self.drop_at = time.monotonic() + 0.5
            elif packet["type"] == "WORLD_ITEM_SHOWN" and self.scenario == "reconnect":
                return []
        if (self.drop_at and time.monotonic() >= self.drop_at and packet["type"] == "PLAYER_UPDATE"
                and packet.get("clientId") == 2):
            self.drop_at = None
            self.proxy.notes.append("dropped")
            return None
        return packet


class LostConnection:
    """Ends the connection of the game at a bad moment, and keeps it away for a while.

    in flight: the changes leave the game and never arrive.
    offline: the player makes the changes without a connection.
    answer lost: the server gets them, the game does not hear of it."""

    AWAY_SECONDS = {"in flight": 4, "offline": 8, "answer lost": 4}
    LASTING = ("WORLD_FLAG", "WORLD_ITEM", "WORLD_TRADE", "WORLD_EGG")

    def __init__(self, proxy, scenario):
        self.proxy = proxy
        self.scenario = scenario
        self.joined_at = self.cut_at = None
        self.is_done = self.is_back = False
        self.lost = []
        proxy.observe = self.from_server

    def is_armed(self):
        # The debug test makes its changes 5 seconds after the save is loaded.
        return not self.is_done and self.joined_at and time.monotonic() - self.joined_at > 2.5

    def from_server(self, packet):
        if packet["type"] == "WORLD_ACK" and self.scenario == "answer lost" and self.is_armed():
            self.lost.append("WORLD_ACK")
            return False
        return None

    def __call__(self, packet):
        now = time.monotonic()
        if packet["type"] == "WORLD_STATE_REQUEST" and self.joined_at is None:
            self.joined_at = now
        elif packet["type"] == "WORLD_STATE_REQUEST" and self.is_done:
            self.is_back = True
        if self.is_armed():
            if self.scenario == "offline":
                self.cut_at = self.cut_at or now
            elif packet["type"] in self.LASTING:
                self.cut_at = self.cut_at or now + 0.5
                if self.scenario == "in flight":
                    self.lost.append(packet["type"])
                    return []
        if self.cut_at and not self.is_done and now >= self.cut_at:
            self.is_done = True
            self.proxy.accepting = False
            threading.Timer(self.AWAY_SECONDS[self.scenario], self.let_in).start()
            return None
        return packet

    def let_in(self):
        self.proxy.accepting = True


def run_lost_connection(args, scenario, index):
    """One game loses its connection around a story flag, an owl statue, a map, a floor,
    two powers, a mask and an egg. Afterwards the room must have each of them once."""
    root = tempfile.mkdtemp(prefix="mmo_test_")
    server_port, proxy_port = args.server_port + 110 + 2 * index, args.proxy_port + 110 + 2 * index
    home = os.path.join(root, "game")
    prepare_home(args.repo, args.template, home, "Alpha", proxy_port, ENEMY_ENTRANCE, ENEMY_POS,
                 {"DebugStoryTest": 1 | 2 | 1024})
    proxy = Proxy(proxy_port, server_port)
    proxy.rewrite = link = LostConnection(proxy, scenario)
    env = dict(os.environ)
    env.setdefault("DISPLAY", args.display)
    env.setdefault("WAYLAND_DISPLAY", args.wayland_display)
    game = None
    server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(server_port), "--state", os.path.join(root, "state.json")],
                              stdout=subprocess.DEVNULL)
    try:
        time.sleep(1)
        proxy.start()
        watcher = WorldClient(server_port, "Watcher", WORLD_SCENE)
        with open(os.path.join(root, "game.out"), "w", encoding="utf-8") as out:
            game = start_game(args, home, env, out, index)
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline and not link.is_back:
            watcher.send({"type": "HEARTBEAT"})
            time.sleep(0.5)
        time.sleep(5)  # the state of the room, and two lines of the test
        log = read_game_log(home)
        world = WorldClient(server_port, "Late", WORLD_SCENE).load_world()
    finally:
        if game is not None:
            signal_game(game, signal.SIGTERM)
            time.sleep(2)
            signal_game(game, signal.SIGKILL)
        server.terminate()
        proxy.stop()
        shutil.rmtree(root, ignore_errors=True)

    before = log.split("[MMOnline] Disconnected")[0]
    was_offline = "set the first flags alone" not in before
    yield (link.is_done and "set the first flags alone" in log and link.is_back and
           was_offline == (scenario == "offline")), "%s: the connection was lost at that moment (%s)" % (
               scenario, ", ".join(link.lost) or "nothing sent")
    wanted = {"story flag": ("20", "6:1"), "owl statue": ("0", "9:5"), "map": ("1", "10:3"), "floor": ("27", "11:2")}
    missing = [name for name, (scene, flag) in wanted.items()
               if not world.get("scenes", {}).get(scene, {}).get(flag, {}).get("on")]
    items = world.get("items", {})
    missing += [name for name, found in (("magic", "p:0" in items), ("double magic", "p:1" in items),
                                         ("mask", any(item.get("item") == ITEM_MASK_BUNNY for item in items.values())))
                if not found]
    yield not missing, "%s: the room has every change (missing: %s)" % (scenario, ", ".join(missing) or "none")
    yield world.get("eggs") == 1, "%s: the room counted the egg once (%s)" % (scenario, world.get("eggs"))
    state = [line for line in log.splitlines() if "story test: state " in line][-1:]
    progress = [line for line in log.splitlines() if "story test: progress " in line][-1:]
    yield (state and progress and "woodfall true" in state[0] and "magic true double true" in state[0] and
           "connected true bunny true eggs 1" in progress[0]), "%s: the player still has them too" % scenario


def run_progress(args):
    print("\n== lost connection ==", flush=True)
    scenarios = list(LostConnection.AWAY_SECONDS)
    results = {}

    def run(index, scenario):
        try:
            results[scenario] = list(run_lost_connection(args, scenario, index))
        except Exception as exc:  # the other scenarios still count
            results[scenario] = [(False, "%s: %r" % (scenario, exc))]

    threads = [threading.Thread(target=run, args=entry) for entry in enumerate(scenarios)]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    return [result for scenario in scenarios for result in results[scenario]]


class ChatWatcher:
    """A player without a game in the scene of the games. It keeps what comes."""

    def __init__(self, port, scene):
        self.client = WorldClient(port, "Watcher", scene)
        self.chat = []
        self.positions = []
        self.ids = {}

    def watch(self, seconds):
        deadline = time.monotonic() + seconds
        while (left := deadline - time.monotonic()) > 0:
            self.client.send({"type": "HEARTBEAT"})
            step = time.monotonic() + min(left, 0.5)
            while time.monotonic() < step:
                self.client.sock.settimeout(max(0.01, step - time.monotonic()))
                try:
                    packet = json.loads(recv_frame(self.client.sock, self.client.inflater))
                except (socket.timeout, OSError):
                    break
                if packet["type"] == "CHAT":
                    self.chat.append(packet)
                elif packet["type"] == "ALL_CLIENT_STATE":
                    self.ids = {entry.get("name"): entry["clientId"] for entry in packet["state"]}
                elif packet["type"] == "PLAYER_UPDATE":
                    self.positions.append((packet["clientId"], packet["pos"]))

    def moved(self, client_id, seconds):
        """How far this player gets in that time."""
        self.positions.clear()
        self.watch(seconds)
        own = [pos for sender, pos in self.positions if sender == client_id]
        return max((math.dist(own[0], pos) for pos in own), default=-1.0)


def bind_enter_to_start(home):
    """Puts Start on Enter too, as some players have it."""
    path = os.path.join(home, "2ship2harkinian.json")
    with open(path, encoding="utf-8") as handle:
        config = json.load(handle)
    controllers = config["CVars"]["gSettings"].setdefault("Controllers", {})
    controllers.setdefault("ButtonMappings", {})["P0-B4096-KB28"] = {
        "Bitmask": 4096, "ButtonMappingClass": "KeyboardKeyToButtonMapping", "KeyboardScancode": 28}
    buttons = controllers.setdefault("Port1", {}).setdefault("Buttons", {})
    buttons["4096ButtonMappingIds"] = buttons.get("4096ButtonMappingIds", "") + "P0-B4096-KB28,"
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(config, handle, indent=4)


def run_temple(args):
    """The moving parts, valves and seesaws of the Great Bay Temple look the same for two players."""
    # Name, room, start, and the part that the first player stands on.
    rooms = (("valves", 8, (150., 60., 1560.), None), ("elevators", 9, (2880., -380., -1240.), (0x60, 0)),
             ("seesaws", 10, (3190., -430., 765.), (0x63, 1)), ("shaft", 0, (0., 420., 200.), (0xE336, 0)))
    quick = argparse.Namespace(**vars(args))
    quick.start_delay = 1
    done = "Test temple done 700"

    def seconds(match):
        return int(match[1]) * 3600 + int(match[2]) * 60 + float(match[3])

    def read(log):
        parts, cameras = {}, []
        stamp = r"\[(?:\d+-\d+-\d+ )?(\d+):(\d+):([\d.]+)\].*Test temple "
        for row in re.finditer(stamp + r"part (\w+) (\w+) flag (\w+) value (-?[\d.]+) frame (\d+)", log):
            parts.setdefault((int(row[4], 16), int(row[5], 16)), []).append(
                (seconds(row), float(row[7]), row[6] == "true", int(row[8])))
        for row in re.finditer(stamp + r"camera (-?\d+) frame (\d+)", log):
            cameras.append((int(row[5]), int(row[4])))
        rides = {who: [((int(row[4], 16), int(row[5])), float(row[6]), int(row[7])) for row in re.finditer(
            stamp + r"%s \w+ (\w+) part (\d) above (-?[\d.]+).* frame (\d+)" % who, log)] for who in ("rides", "sees")}
        return parts, cameras, rides

    def play(number):
        name, room, pos, ride = rooms[number]
        port = args.server_port + 160 + number * 2
        _, proxy = run_case(quick, args.repo, "temple " + name, None, 70, port, port + 1, 0x46 << 9, pos,
                            {"DebugEnvironmentTest": 22}, {"DebugEnvironmentTest": 23}, room=room,
                            ready=lambda a, b: done in a and done in b)
        logs = proxy.alpha_text, proxy.beta_text
        if args.keep:
            for who, log in zip(("first", "second"), logs):
                with open(os.path.join(tempfile.gettempdir(), "mmo_temple_%d_%s.log" % (number, who)), "w") as file:
                    file.write(log)
        results = [(all(done in log for log in logs), name + ": the test ran to its end for both players")]
        (first, first_cameras, first_rides), (second, second_cameras, second_rides) = map(read, logs)
        results.append((bool(first) and set(first) == set(second), "%s: both have the same parts (%s)" % (
            name, ", ".join("%X/%X" % key for key in sorted(first)))))
        for key in sorted(set(first) & set(second)):
            is_angle = key[0] == 0x15F or key[1] >> 8 & 3 == 3
            gaps, changes = [], 0
            for (time_a, a, flag, frame), (_, before, _, _) in zip(first[key][1:], first[key]):
                changes += a != before
                if frame < 60:
                    continue  # They find each other first.
                near = min(second[key], key=lambda row: abs(row[0] - time_a))
                if abs(near[0] - time_a) < 0.06:
                    gap = abs(a - near[1])
                    gaps.append(min(gap, 65536 - gap) if is_angle else gap)
            gaps.sort()
            usual = gaps[int(len(gaps) * 0.9)] if gaps else -1
            # A wheel turns 364 of 65536 in a frame and the paddles 500, a seesaw up to 450. An
            # elevator goes 6 units. The snapshot is one to three frames old.
            limit = 20 if key[0] == 0x222 else 1500
            # The fall of a seesaw is short, and starts later for the one who does not cause it.
            fits = usual >= 0 and (usual <= limit or key[0] == 0x21B and not is_angle)
            fits = fits and (not is_angle or gaps[-1] < 0x2000)
            ends = [side[key][-1][1:3] for side in (first, second)]
            if key[0] == 0x21B and not is_angle:
                fits = fits and ends[0] == ends[1]
            results.append((fits, "%s %X/%X: moved in %d of %d samples, apart: 90%% within %.0f, most %.0f" % (
                name, key[0], key[1], changes, len(first[key]), usual, gaps[-1] if gaps else -1)))

        if ride is not None:
            # The second player steps on the seesaw, at frame 250. The first one is on the others from frame 40.
            rides, sees, start = first_rides["rides"], second_rides["sees"], 60
            if name == "seesaws":
                rides, sees, start = second_rides["rides"], first_rides["sees"], 270
            stood = {frame: above for key, above, frame in rides if key == ride and frame > start}
            seen = sorted(above for key, above, frame in sees if key == ride and frame > start)
            # The walls push the player off the shaft again and again, and a step on or off takes some frames.
            seen_frames = len(seen)
            seen = seen[len(seen) // 4:len(seen) - len(seen) // 4]
            heights = sorted(stood.values())
            results.append((min(len(stood), seen_frames) > (80 if name == "shaft" else 300),
                            "%s: one player rides (%d frames) and the other sees it (%d)" % (name, len(stood), seen_frames)))
            if stood and seen:
                results.append((min(seen) > heights[0] - 5 and max(seen) < heights[-1] + 5,
                                "%s: the rider stays on the part, %.0f to %.0f above it, seen at %.0f to %.0f" % (
                                    name, heights[0], heights[-1], min(seen), max(seen))))
        if name == "seesaws":
            seesaw = [[(frame, value) for _, value, _, frame in side[(0x21B, 0x63)]] for side in (first, second)]
            tilts = [[next(value for frame, value in side if frame >= at) for at in (30, 200, 400)] for side in seesaw]
            results.append((tilts[0] == tilts[1] and tilts[0][0] > 0 > tilts[0][1] and tilts[0][2] > 0,
                            "seesaws: each player's weight tips it for both (%s)" % (tilts,)))
        if name == "valves":
            valve = (0x174, 0x1331)
            sides = first[valve], second[valve]
            flags = [[next(flag for _, _, flag, frame in side if frame >= at) for at in (50, 380)] + [side[-1][2]]
                     for side in sides]
            results.append((all(row == [False, True, False] for row in flags),
                            "valves: one push each changes the water, and changes it back (%s)" % flags))
            turned = [[round(next(value for _, value, _, frame in side if frame >= at) / 16384) for at in (50, 380)]
                      + [round(side[-1][1] / 16384)] for side in sides]
            results.append((turned[0] == turned[1] and turned[0][0] != turned[0][1] != turned[0][2],
                            "valves: the valve turns for both (%s)" % turned))
            # The first player pushes at frame 60 and the second at frame 400.
            seen = [sorted({frame for frame, camera in cameras if camera != -1}) for cameras in (first_cameras, second_cameras)]
            results.append((any(60 < frame < 390 for frame in seen[0]) and not any(60 < frame < 390 for frame in seen[1]),
                            "valves: only the player who pushes sees the camera (%s)" % (seen,)))
            results.append((any(frame > 400 for frame in seen[1]) and not any(frame > 410 for frame in seen[0]),
                            "valves: the same the other way round"))
        return results

    with ThreadPoolExecutor(2) as pool:
        for results in pool.map(play, [i for i, room in enumerate(rooms) if not args.scene or args.scene.lower() in room[0]]):
            yield from results


def run_soaring(args):
    """A player soars away from the inverted Stone Tower. It turns back only when nobody else is there."""
    print("\n== soaring from the inverted tower ==", flush=True)
    tower, inverted, temple, flag = 0x58, 0x59, 0x18, "0:20"
    # Where the other player is, and whether that is a second game.
    scenarios = (("on the tower", inverted, True), ("in the temple", temple, False),
                 ("in Clock Town", SOUTH_CLOCK_TOWN, False))

    def play(number):
        where, scene, is_game = scenarios[number]
        root = tempfile.mkdtemp(prefix="mmo_test_")
        port = args.server_port + 140 + number
        games, homes, results = [], [], []
        with open(os.path.join(root, "server.log"), "wb") as out:
            server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state", os.path.join(root, "state.json")],
                                      stdin=subprocess.PIPE, stdout=out)

        def scenes(index):
            return [int(row) for row in re.findall(r"Scene changed to (\d+):", read_game_log(homes[index]))]

        def wait(ready, seconds):
            deadline = time.monotonic() + seconds
            while time.monotonic() < deadline and not ready():
                other.send({"type": "HEARTBEAT"})
                time.sleep(0.3)
            return ready()

        try:
            time.sleep(0.5)
            other = WorldClient(port, "Other", SOUTH_CLOCK_TOWN if is_game else scene)
            other.load_world()
            other.progress(tower, 0, 20, False)
            for index in range(1 + is_game):
                homes.append(os.path.join(root, "game%d" % index))
                # The test mode soars; the second game only stands there.
                prepare_home(args.repo, args.template, homes[index], "Game%d" % index, port, 0x56 << 9,
                             (-20.0, 1460.0, -230.0), {"DebugEnvironmentTest": 0 if index else 21})
                with open(os.path.join(root, "game%d.out" % index), "w", encoding="utf-8") as out:
                    games.append(start_game(args, homes[index], os.environ, out, number * 2 + index))
            soars = wait(lambda: "Test soars away" in read_game_log(homes[0]), 40)
            before = scenes(1) if is_game else []
            arrives = wait(lambda: scenes(0)[-1:] == [SOUTH_CLOCK_TOWN], 30)
            results.append((soars and arrives, "%s: the player soars to Clock Town (%s)" % (where, scenes(0))))
            wait(lambda: False, 6)  # a flip takes four seconds
            is_inverted = other.load_world().get("scenes", {}).get(str(tower), {}).get(flag, {}).get("on")
            is_used = scene != SOUTH_CLOCK_TOWN
            results.append((is_inverted is is_used, "%s: the tower %s" % (
                where, "stays inverted" if is_used else "turns back when nobody is there")))
            if is_game:
                after = scenes(1)
                results.append((after == before and after[-1:] == [inverted],
                                "%s: the other player stays on the inverted tower (%s)" % (where, after)))
        finally:
            if args.keep:
                for index, home in enumerate(homes):
                    with open(os.path.join(tempfile.gettempdir(), "mmo_soaring_%d_%d.log" % (number, index)), "w",
                              encoding="utf-8") as handle:
                        handle.write(read_game_log(home))
            for game in games:
                signal_game(game, signal.SIGTERM)
            server.terminate()
            time.sleep(1.5)
            for game in games:
                signal_game(game, signal.SIGKILL)
            shutil.rmtree(root, ignore_errors=True)
        return results

    with ThreadPoolExecutor(len(scenarios)) as pool:
        for results in pool.map(play, range(len(scenarios))):
            yield from results


class LobbyGame:
    """A hidden game at the file select, with a keyboard."""

    def __init__(self, args, root, port, name, index):
        self.name = name
        self.home = os.path.join(root, name.lower())
        self.runtime = os.path.join(root, "wl-%d" % index)
        self.keyboard = None
        self.mark = 0
        prepare_home(args.repo, args.template, self.home, name, port)
        path = os.path.join(self.home, "2ship2harkinian.json")
        with open(path, encoding="utf-8") as handle:
            config = json.load(handle)
        config["CVars"]["gEnhancements"]["Cutscenes"].update(SkipToFileSelect=1, SkipIntroSequence=0)
        # The keys of the test: X is A, C is B and the space bar is Start.
        controllers = config["CVars"]["gSettings"].setdefault("Controllers", {})
        for mask, key in ((32768, 45), (16384, 46), (4096, 57)):
            mapping = "P0-B%d-KB%d" % (mask, key)
            controllers.setdefault("ButtonMappings", {})[mapping] = {
                "Bitmask": mask, "ButtonMappingClass": "KeyboardKeyToButtonMapping", "KeyboardScancode": key}
            controllers.setdefault("Port1", {}).setdefault("Buttons", {})["%dButtonMappingIds" % mask] = mapping + ","
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(config, handle, indent=4)
        with open(os.path.join(root, name + ".out"), "w", encoding="utf-8") as out:
            self.process = start_game(args, self.home, os.environ, out, index)

    def new_log(self):
        return read_game_log(self.home)[self.mark:]

    def forget(self):
        """The next wait only looks at what comes after this."""
        self.mark = len(read_game_log(self.home))

    def wait(self, pattern, seconds=8.0):
        """The first line of the log with this text, or None."""
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            found = re.search("^.*(?:%s).*$" % pattern, self.new_log(), re.M)
            if found:
                return found.group(0)
            time.sleep(0.1)
        return None

    def press(self, *keys):
        from virtual_keyboard import VirtualKeyboard

        if self.keyboard is None:
            self.keyboard = VirtualKeyboard(self.runtime)
            time.sleep(0.5)
        for index, key in enumerate(keys):
            if index:
                time.sleep(1.2)  # the file select moves its buttons
            self.keyboard.tap(key)

    def statuses(self):
        """The last list of players that the game got: the host and the status by client id."""
        found = re.findall(r"Lobby: host (\d+), players (\[.*\])", self.new_log())
        if not found:
            return 0, {}
        return int(found[-1][0]), {entry["clientId"]: entry["status"] for entry in json.loads(found[-1][1])}

    def sees(self, statuses, seconds=5.0):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if sorted(self.statuses()[1].values()) == sorted(statuses):
                return True
            time.sleep(0.1)
        return False

    def shot(self, path):
        subprocess.run(["grim", path], check=False,
                       env=dict(os.environ, XDG_RUNTIME_DIR=self.runtime, WAYLAND_DISPLAY="wayland-0"))


def log_time(line):
    """The time of a line in the log of a game, in seconds of the day."""
    hours, minutes, seconds = re.match(r"\[(\d+):(\d+):([\d.]+)\]", line).groups()
    return int(hours) * 3600 + int(minutes) * 60 + float(seconds)


def run_lobby(args):
    """Two hidden games make a new file with key presses and meet in the lobby."""
    print("\n== lobby ==", flush=True)
    if not args.headless:
        yield None, "the lobby case types into hidden games, so it needs --headless"
        return
    root = tempfile.mkdtemp(prefix="mmo_test_")
    port = args.server_port + 130
    games, server = [], None

    def start_server():
        with open(os.path.join(root, "server.log"), "ab") as out:
            return subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state", os.path.join(root, "state.json")],
                                    stdin=subprocess.PIPE, stdout=out)

    def shots(name):
        if args.keep and shutil.which("grim"):
            for game in games:
                game.shot(os.path.join(tempfile.gettempdir(), "mmo_lobby_%s_%s.png" % (name, game.name.lower())))

    try:
        server = start_server()
        time.sleep(0.5)
        for index, name in enumerate(("Alpha", "Beta")):
            games.append(LobbyGame(args, root, port, name, index))
        ready = [game.wait("reads the room's save slots", 40) for game in games]
        yield all(ready), "both games show the slots of the room"
        if not all(ready):
            return
        time.sleep(3)
        # A new file with the name A, and open it.
        with ThreadPoolExecutor(2) as pool:
            list(pool.map(lambda game: game.press("x", "x", "x", " ", "x", "x", "x"), games))
        yield all(game.wait("Lobby: joined") for game in games), "a new file opens the lobby"
        yield all(game.sees(["waiting", "waiting"]) for game in games), "both see two players who are not ready"
        hosts = {game.statuses()[0] for game in games}
        yield hosts == {min(games[0].statuses()[1], default=0)}, "the first player is the host for both (%s)" % hosts
        own = [re.findall(r"client (\d+) joined room '\w+' as %s" % game.name,
                          open(os.path.join(root, "server.log"), encoding="utf-8").read()) for game in games]
        host, guest = games if int(own[0][0]) in hosts else games[::-1]
        shots("waiting")

        host.press("x")
        yield bool(host.wait("asks before a start")) and not guest.wait("Lobby: starts", 1.5), \
            "the host is asked before a start without the other"
        guest.press("x")
        yield host.sees(["ready", "waiting"]), "the host sees that the guest is ready"
        shots("ready")
        guest.press("x")
        yield host.sees(["waiting", "waiting"]), "the guest takes it back"

        guest.forget()
        guest.press("c")
        yield bool(guest.wait("Lobby: left")) and host.sees(["choosing", "waiting"]), "B leaves to the file select"
        time.sleep(2.5)
        guest.press("x", "x")
        yield bool(guest.wait("Lobby: joined")) and host.sees(["waiting", "waiting"]), "the same file opens the lobby again"

        guest.press("x")
        yield host.sees(["ready", "waiting"]), "the guest is ready"
        for game in games:
            game.forget()
        server.terminate()
        server.wait(10)
        time.sleep(1)
        shots("lost")
        server = start_server()
        back = [game.wait("Lobby: joined", 30) for game in games]
        yield all(back) and all(game.sees(["ready", "waiting"]) for game in games), \
            "after a restart of the server both are back, and the guest is still ready"

        time.sleep(3)  # the pings
        host.press("x")
        starts = [game.wait("Lobby: goes into the game") for game in games]
        yield all(starts), "the host starts the game for both"
        runs = [game.wait("Lobby: the cutscene runs", 20) for game in games]
        yield all(runs), "the opening cutscene runs in both games (%s)" % [line and line[-10:] for line in runs]
        if not all(starts + runs):
            return
        gaps = [abs(log_time(lines[0]) - log_time(lines[1])) for lines in (starts, runs)]
        yield max(gaps) < 0.25, "they start %.0f ms apart, and their cutscenes %.0f ms" % (
            gaps[0] * 1000, gaps[1] * 1000)
        time.sleep(3)
        shots("cutscene")

        late = WorldClient(port, "Late", -1)
        late.send({"type": "LOBBY_JOIN"})
        start = late.expect("LOBBY_START") or {}
        yield start.get("late") is True, "a player who comes later goes into the running game at once"
        yield all(game.process.poll() is None for game in games), "both games still run"
        late.close()
    finally:
        for game in games:
            if game.keyboard is not None:
                game.keyboard.close()
            if args.keep:
                with open(os.path.join(tempfile.gettempdir(), "mmo_lobby_%s.log" % game.name.lower()), "w",
                          encoding="utf-8") as handle:
                    handle.write(read_game_log(game.home))
            signal_game(game.process, signal.SIGTERM)
        if server is not None and server.poll() is None:
            server.terminate()
        time.sleep(1.5)
        for game in games:
            signal_game(game.process, signal.SIGKILL)
        shutil.rmtree(root, ignore_errors=True)


def run_chat(args):
    """Two hidden games. Real key presses open the chat, write, cancel and send, while the
    same keys move the player otherwise. Then the terminal changes the clock of both."""
    if not args.headless:
        yield None, "the chat case types into hidden games, so it needs --headless"
        return
    from virtual_keyboard import CTRL, VirtualKeyboard

    root = tempfile.mkdtemp(prefix="mmo_test_")
    port = args.server_port + 120
    names = ("Alpha", "Beta")
    homes = [os.path.join(root, name.lower()) for name in names]
    server_log = os.path.join(root, "server.log")
    games, keyboard, shots = [], None, 0

    def log(index=0):
        return read_game_log(homes[index])

    def command(line):
        with open(server_log, encoding="utf-8") as handle:
            before = len(handle.read().splitlines())
        server.stdin.write(line.encode() + b"\n")
        server.stdin.flush()
        time.sleep(0.3)
        with open(server_log, encoding="utf-8") as handle:
            return [text[2:] for text in handle.read().splitlines()[before:] if text.startswith("> ")]

    def shot(name):
        if args.keep and shutil.which("grim"):
            for index in range(len(games)):
                runtime = os.path.join(root, "wl-%d" % index)
                subprocess.run(["grim", os.path.join(root, "%s-%d.png" % (name, index))], check=False,
                               env=dict(os.environ, XDG_RUNTIME_DIR=runtime, WAYLAND_DISPLAY="wayland-0"))

    with open(server_log, "wb") as out:
        server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state", os.path.join(root, "state.json")],
                                  stdin=subprocess.PIPE, stdout=out)
    try:
        time.sleep(1)
        watcher = ChatWatcher(port, SOUTH_CLOCK_TOWN)
        for index, name in enumerate(names):
            # Song test 2: yes to every vote.
            prepare_home(args.repo, args.template, homes[index], name, port, SOUTH_CLOCK_TOWN_ENTRANCE,
                         extra_cvars={"DebugSongTest": 2, **({"PingKey": "O"} if name == "Beta" else {})})
            bind_enter_to_start(homes[index])
            with open(os.path.join(root, name + ".out"), "w", encoding="utf-8") as out:
                games.append(start_game(args, homes[index], os.environ, out, index))
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline and len(set(sender for sender, _ in watcher.positions)) < len(names):
            watcher.watch(0.5)
        watcher.watch(6)
        alpha = watcher.ids["Alpha"]
        keyboard = VirtualKeyboard(os.path.join(root, "wl-0"))
        time.sleep(0.5)

        keyboard.key("w", True)
        walked = watcher.moved(alpha, 1.0)
        keyboard.key("w", False)
        yield walked > 30, "without the chat, W walks (%.0f units)" % walked

        watcher.client.send({"type": "HEARTBEAT", "sentMs": 1, "pingMs": 180})
        keyboard.tap("tab")
        watcher.watch(0.5)
        yield "Ping menu" not in log(), "Tab is only for the textures"
        keyboard.tap("p")
        watcher.watch(3)
        shot("pings")
        shown = re.findall(r"Ping menu: own (\d+) ms, room (\{.*\})", log())
        rooms = [json.loads(room) for _, room in shown]
        yield shown and int(shown[-1][0]) < 40 and rooms[-1].get(str(watcher.ids["Watcher"])) == 180 and \
            len(rooms[-1]) == 3, "P shows the pings of the three players (%s)" % (shown[-1:] or "nothing")
        keyboard.key("w", True)
        walked = watcher.moved(alpha, 1.0)
        keyboard.key("w", False)
        yield walked > 30, "with the ping menu open, W still walks (%.0f units)" % walked
        keyboard.tap("p")
        watcher.watch(0.5)
        yield "Ping menu: closed" in log(), "P closes the ping menu again"
        other = VirtualKeyboard(os.path.join(root, "wl-1"))
        time.sleep(0.5)
        other.tap("p")
        watcher.watch(0.5)
        opened = "Ping menu: open" in log(1)
        other.tap("o")
        watcher.watch(0.5)
        yield not opened and "Ping menu: open" in log(1), "a player with another key uses that one and not P"
        other.tap("o")
        other.close()

        # Letters, space (Start), Tab and Ctrl+R (a reset) all do something in the game.
        watcher.watch(1)
        keyboard.tap("y")
        watcher.watch(0.3)
        keyboard.type("Wax sword up ")
        keyboard.tap("tab")
        keyboard.tap("r", CTRL)
        shot("typing")
        keyboard.key("w", True)
        still = watcher.moved(alpha, 1.0)
        keyboard.key("w", False)
        yield 0 <= still < 5, "while typing, the same keys do not move the player (%.1f units)" % still
        keyboard.tap("esc")
        watcher.watch(0.5)
        yield not watcher.chat and "Chat: cancelled" in log(), "Escape cancels, and nothing is sent"
        yield log().count("Ping menu: open") == 1, "P does not open the ping menu while typing"

        # The menu would keep the chat closed.
        keyboard.tap("y")
        watcher.watch(0.3)
        keyboard.type("Hello: again")
        # Enter is also Start here, and stays down for a while after it sent the message.
        keyboard.key("enter", True)
        watcher.watch(1)
        keyboard.key("enter", False)
        watcher.watch(1)
        sent = [(packet.get("name"), packet["text"]) for packet in watcher.chat]
        yield sent == [("Alpha", "Hello: again")], "after Escape the chat opens again and sends (%s)" % sent
        yield all("Chat: got 12 bytes from client %d" % alpha in log(index) for index in range(2)), \
            "both games show the message"
        shot("message")
        keyboard.key("w", True)
        walked = watcher.moved(alpha, 1.0)
        keyboard.key("w", False)
        yield walked > 30, "after the message, W walks again, so Enter did not open the pause menu (%.0f units)" % walked
        watcher.watch(0.5)
        keyboard.tap("enter")
        watcher.watch(1.5)
        keyboard.key("w", True)
        still = watcher.moved(alpha, 1.0)
        keyboard.key("w", False)
        yield still < 5, "without the chat, Enter opens the pause menu (%.1f units)" % still
        shot("pause")
        yield "Client %d opened the pause menu" % alpha in log(1), "the guest sees that the host is in the menu"
        other = VirtualKeyboard(os.path.join(root, "wl-1"))
        try:
            time.sleep(0.5)
            other.key("w", True)
            walked = watcher.moved(watcher.ids["Beta"], 1.0)
            other.key("w", False)
            yield "Menu: the world goes on" in log() and walked > 30, (
                "the guest can walk while the host's pause menu is open (%.0f units)" % walked)
            before = len(watcher.positions)
            watcher.watch(3)
            sent = sum(sender == alpha for sender, _ in watcher.positions[before:]) / 3
            yield 17 < sent < 23, "the host sends every step of the world behind its menu (%.1f a second)" % sent
        finally:
            other.close()
        keyboard.tap("enter")
        watcher.watch(2)
        shot("unpause")
        watcher.watch(0.5)  # what came during the screenshot does not count below
        yield "Client %d closed the pause menu" % alpha in log(1), "and that they closed it"
        ran = re.search(r"the world went on for (\d+) ms, (\d+) frames of the menu, (\d+) of the world", log())
        menu, world = (int(ran[index]) * 1000 / int(ran[1]) for index in (2, 3)) if ran else (0, 0)
        yield 27 < menu < 32 and 18 < world < 21.5, (
            "the menu runs at its own speed and the world behind it at the usual one (%.1f and %.1f frames a second)"
            % (menu, world))
        before = len(watcher.positions)
        watcher.watch(3)
        sent = sum(sender == alpha for sender, _ in watcher.positions[before:]) / 3
        yield 17 < sent < 23, "after the menu, the game runs at its usual speed again (%.1f a second)" % sent

        watcher.chat.clear()
        keyboard.tap("/")
        watcher.watch(0.3)
        keyboard.type("time")
        keyboard.tap("enter")
        watcher.watch(1)
        yield "Chat: sent 5 bytes" in log() and ", a notice" in log() and not watcher.chat, \
            "the slash opens the chat for a command, and only this player sees the reply"
        shot("command")

        # Each game reports the clock that it shows itself.
        for line, day, clock in (("/settime 2 14:30", 2, 14.5), ("/settime 2 20:00", 2, 20.0),
                                 ("/settime 3 10:00", 3, 10.0), ("/settime 1 9:00", 1, 9.0)):
            command(line)
            wanted, shown = [], []
            for _ in range(16):
                watcher.watch(1)
                shown = command("/time")[1:]
                found = [re.search(r"(\w+): day (\d), (\d+):(\d+)", text) for text in shown]
                wanted = [match.group(1) for match in found if match and int(match.group(2)) == day and
                          0 <= int(match.group(3)) + int(match.group(4)) / 60 - clock < 1]
                if set(names) <= set(wanted):
                    break
            yield set(names) <= set(wanted), "%s reaches both games (%s)" % (line, "; ".join(
                text.strip() for text in shown))
        shot("clock")

        command("/admin Alpha")
        for line in ("help", "settime 1 11:00"):
            keyboard.tap("/")
            watcher.watch(0.3)
            keyboard.type(line)
            keyboard.tap("enter")
            watcher.watch(1.5)
            shot(line.split()[0])
        shown = command("/time")[1:]
        yield all(any(name + ": day 1, 11:" in text for text in shown) for name in names), \
            "an admin changes the clock of both games from the chat (%s)" % "; ".join(text.strip() for text in shown)
        watcher.client.send({"type": "SDT_REQUEST"})
        watcher.client.send({"type": "SDT_VOTE", "agree": True})
        shown = []
        for _ in range(25):
            watcher.watch(1)
            shown = command("/time")[1:]
            if all(any(re.search(name + ": day 1, 18:", text) for text in shown) for name in names):
                break
        else:
            yield False, "a Song of Double Time still works after that (%s)" % "; ".join(shown)
            return
        yield True, "a Song of Double Time still works after that (%s)" % "; ".join(text.strip() for text in shown)
    finally:
        if keyboard is not None:
            keyboard.close()
        for game in games:
            signal_game(game, signal.SIGTERM)
        time.sleep(2)
        for game in games:
            signal_game(game, signal.SIGKILL)
        server.terminate()
        if args.keep:
            print("  logs: %s" % root)
        else:
            shutil.rmtree(root, ignore_errors=True)


def run_hearts(args):
    for scenario, alpha, beta in (("host", 1, 2), ("guest", 2, 1), ("simultaneous", 1, 1), ("reconnect", 1, 2)):
        _, proxy = run_case(
            args, args.repo, "Boss heart " + scenario, lambda p: HeartRewriter(p, scenario), 35,
            args.server_port + 100, args.proxy_port + 100, 0x6B << 9, (54., 240., -2324.),
            {"DebugHeartTest": alpha}, {"DebugHeartTest": beta},
            ready=lambda a, b: all("Boss heart frame 180 " in log for log in (a, b)),
        )
        collectors = sorted(note[1] for note in proxy.notes if isinstance(note, tuple) and note[0] == "collector")
        expected = [i for i, mode in enumerate((alpha, beta), 1) if mode == 1]
        yield collectors == expected, f"{scenario} pickup came from the expected player(s) {expected}"
        if scenario == "reconnect":
            yield ("dropped" in proxy.notes and proxy.beta_text.count("[MMOnline] Connected") >= 2), "guest reconnected"
        for name, log in (("host", proxy.alpha_text), ("guest", proxy.beta_text)):
            yield ("Boss heart frame 20 live 1 HP gain 0 collected 0" in log and
                   all(f"Boss heart frame {frame} live 0 HP gain 16 collected 1" in log for frame in (100, 180))), (
                       f"{name} gained exactly one heart and had no container left to collect")


class RepeatBreaks:
    """Deliver two copies of each break. A duplicate must not award another drop."""

    def __init__(self, proxy):
        self.proxy = proxy

    def __call__(self, packet):
        row = packet.get("environment")
        if packet.get("type") == "ENEMY_HIT" and row and row[1] == "break":
            self.proxy.notes.append("repeated break")
            return [packet, packet]
        return packet


def run_environment(args):
    def play(name, scene, pos, done, room=0, host=False, rewrite=None):
        _, proxy = run_case(
            args, args.repo, name, rewrite, 36, args.server_port + 90, args.proxy_port + 90,
            scene << 9, pos, {"DebugEnvironmentTest": 1 if host else 2},
            {"DebugEnvironmentTest": 2 if host else 1}, room=room,
            ready=lambda a, b: done in a and done in b,
        )
        return proxy.alpha_text, proxy.beta_text, proxy.notes

    def patrol(log):
        rows = re.findall(r"Test patrol frame (\d+) state (\d) x ([-.\d]+) z ([-.\d]+)", log)
        samples = {int(t): (int(state), float(x), float(z)) for t, state, x, z in rows}
        if not all(t in samples for t in range(60, 281, 20)):
            return False
        _, x, z = samples[60]
        return all(state == int(t <= 240) and abs(px - x) + abs(pz - z) < 3
                   for t, (state, px, pz) in samples.items() if 60 <= t <= 280)

    for host in (False, True):
        label = "host" if host else "guest"
        a, b, _ = play("Fortress " + label + " arrow", 0x11, (2630., 280., -1440.),
                       "Test patrol frame 280 ", host=host)
        shooter, observer = (a, b) if host else (b, a)
        yield ("Test guard AC_HIT 234 attacker 15" in shooter and "Test guard AC_HIT 234" not in observer
               and ',"down",1,200,' in observer), label + " arrow hit locally and reached the other client"
        yield patrol(a) and patrol(b), "both guards stayed in place through knockout and recovery"
        yield all("Test stun frame 100 state 2" in log and "Test stun frame 240 state 0" in log
                  for log in (a, b)), "Deku nut stun and recovery reached both clients"
        yield all(log.count("Test removed [557,32575,") == 1 and log.count("Test removed [229,") == 3
                  for log in (a, b)), "barrel and three large crates disappeared once"

    a, b, notes = play("Fortress waterway", 0x20, (540., -1010., 1130.), "Test mine 1480 frame 100 ",
                       room=12, rewrite=RepeatBreaks)
    yield notes.count("repeated break") == 4 and all(
        log.count("Test removed [557,") == 3 and log.count("Test removed [389,") == 1
        and "Test mine 1480 frame 100" in log and "Test mine 1560 frame 100" not in log
        for log in (a, b)), "three panels and only the touched mine broke once despite repeated events"
    def positions(log, prefix):
        return {int(t): (float(x), float(y), float(z)) for t, x, y, z in re.findall(
            prefix + r" frame (\d+)(?: phase 3)? x ([-.\d]+) y ([-.\d]+) z ([-.\d]+)", log)}

    def close(first, second, frames, tolerance):
        return all(t in first and t in second and sum((x-y)**2 for x, y in zip(first[t], second[t])) < tolerance**2
                   for t in frames)

    ma, mb = (positions(log, "Test mine 1560") for log in (a, b))
    yield ('"push"' in a and close(ma, mb, (40, 60), 16) and abs(ma[60][0] - 1560) > 5), "mine reacted to guest knockback"

    a, b, _ = play("Termina Field sign and bean", 0x2A, (-3210., -222., 4130.), "Test bean frame 320 ")
    def sign(log):
        match = re.search(r"Test sign frame 80 parts (\d+)", log)
        return match and match[1]
    yield (sign(a) is not None and sign(a) == sign(b) != "65535" and
           all("Test sign frame 200 parts 65535" in log for log in (a, b))), "sign cut and repair agreed"
    yield all("Test bean frame 180 phase 1" in log and "Test bean frame 220 phase 2" in log
              for log in (a, b)), "watering grew the platform without reloading"
    ba, bb = (positions(log, "Test bean") for log in (a, b))
    yield close(ba, bb, (260, 280, 300, 320), 45) and abs(ba[320][0] - ba[260][0]) > 100, "both clients followed the ride"


# Entrance, room, a spot to stand and the actors that a switch removes there: id, x, z.
OBSTACLES = (
    ("Milk Road", 0x1F, 0, (-5800., 80., 1550.), {(0x16D, -5837, 1398): "ranch boulder"}),
    ("Astral Observatory", 0x26, 0, (-600., -570., 3090.), {(0x28D, -500, 3090): "bombable wall"}),
    ("Ocean Spider House hall", 0x25, 0, (0., 560., 260.),
     {(0x20E, 0, 170): "bombable wall", (0x125, 4, -909): "web", (0x125, -141, -906): "web"}),
    ("Ocean Spider House fireplace", 0x25, 3, (400., -110., -1263.),
     {(0x20F, 716, -1263): "fireplace gate", (0x125, 179, -1499): "web", (0x1F4, 193, -1012): "web tent"}),
    ("Swamp Spider House", 0x24, 4, (512., 20., -950.), {(0x25F, 512, -1094): "sleeping scrub"}),
    ("Woodfall Temple", 0x18, 1, (0., -1400., 600.),
     {(0x13A, 0, 270): "lily", (0x13A, -270, 0): "lily", (0x13A, 270, 0): "lily"}),
    ("Woodfall Temple ivy", 0x18, 11, (-2000., 20., 250.), {(0x1BE, -2000, 90): "ivy"}),
    ("Snowhead Temple", 0x1E, 7, (-1400., 620., 951.),
     {(0x1A1, -1563, 951): "bombable wall", (0x1C8, -1185, 825): "icicle"}),
    ("Stone Tower Temple", 0x13, 2, (-1100., 20., -390.),
     {(0x255, -1350, -1350): "bombable floor", (0x255, -1260, -390): "bombable wall"}),
    ("Ikana Castle", 0x1A, 0, (-409., 20., -934.), {(0x285, 516, -1666): "ceiling", (0x1CF, -930, -2145): "sun block"}),
    ("Beneath the Graveyard", 0x05, 3, (-1160., 20., -700.), {(0x258, -1160, -840): "bombable wall"}),
    ("Ikana Graveyard", 0x40, 0, (100., 80., 200.), {(0x1E3, 235, 426): "gravestone"}),
    ("Link's trial on the moon", 0x63, 3, (0., 200., -2600.), {(0x298, 0, -2740): "bombable wall"}),
)


def run_obstacles(args):
    """One player breaks what a switch removes. It must go for the other one too, without a reload."""
    def states(log):
        rows = re.findall(r"Test obstacle (\d+) (-?\d+) (-?\d+) frame (\d+) whole (\w+)", log)
        return {((int(i), int(x), int(z)), int(frame)): whole == "true" for i, x, z, frame, whole in rows}

    def play(number):
        name, scene, room, pos, actors = OBSTACLES[number]
        port = args.server_port + 100 + number * 2
        done = "Test frame 200"
        _, proxy = run_case(quick, args.repo, name, None, 75, port, port + 1, scene << 9, pos,
                            {"DebugEnvironmentTest": 2}, {"DebugEnvironmentTest": 1}, room=room,
                            ready=lambda a, b: done in a and done in b)
        if args.keep:
            for who, log in (("observer", proxy.alpha_text), ("breaker", proxy.beta_text)):
                with open(os.path.join(tempfile.gettempdir(), "mmo_obstacles_%d_%s.log" % (number, who)), "w") as file:
                    file.write(log)
        if done not in proxy.alpha_text or done not in proxy.beta_text:
            yield False, name + ": the test ran to its end for both players"
            return
        observer, breaker = states(proxy.alpha_text), states(proxy.beta_text)
        for key, what in actors.items():
            text = "%s: %s at %d, %d" % (name, what, key[1], key[2])
            if not observer.get((key, 20)) or not breaker.get((key, 20)):
                yield False, text + " was not there for both players at the start"
            else:
                yield not breaker.get((key, 200)), text + " broke for the player who hit it"
                yield not observer.get((key, 200)), text + " is gone for the other player"

    quick = argparse.Namespace(**{**vars(args), "start_delay": 2, "keep": False})
    chosen = [i for i, row in enumerate(OBSTACLES) if not args.scene or args.scene.lower() in row[0].lower()]
    # Three at a time: each one is two games.
    with ThreadPoolExecutor(3) as pool:
        for results in pool.map(lambda number: list(play(number)), chosen):
            yield from results


# Name, entrance, room, place of the players, mode of the first player and of the second one,
# and how many actors of each id must change. In mode 3 a player hits everything, in mode 5
# everything but the boulders and the mines in the air, and in mode 4 the player only watches.
# The first player is the room master.
FAIRY, BUBBLE, SPIDER, TOKEN, ICICLE, HIVE, PAINTING = 0x1B0, 0x1B1, 0x50, 0xE3, 0x11F, 0xE4, 0x210
PILLAR, MIRROR, MINE, SNOWBALL, BOULDER, ICE, LILY, GRASS = 0x273, 0x219, 0x185, 0x1DC, 0x99, 0x179, 0x1B9, 0x10B
CHANDELIER, SIRLOIN = 0x240, 0xB9
TRAP, BOAT = 0x8D, 0x22C
THINGS = (
    ("Gibdo beans guest", 0x48, 0, (185., 0., 180.), 4, 5, {0x1DA: 1}),
    ("Gibdo beans host", 0x48, 0, (185., 0., 180.), 5, 4, {0x1DA: 1}),
    ("Gibdo beans both", 0x48, 0, (185., 0., 180.), 5, 5, {0x1DA: 1}),
    ("Gibdo grab guest", 0x48, 0, (185., 0., 180.), 15, 16, {}),
    ("Gibdo grab host", 0x48, 0, (185., 0., 180.), 16, 15, {}),
    ("Gibdo grab masked guest", 0x48, 0, (185., 0., 180.), 17, 16, {}),
    ("Gibdo grab masked host", 0x48, 0, (185., 0., 180.), 16, 17, {}),
    ("Gibdo grab rescue guest", 0x48, 0, (185., 0., 180.), 20, 16, {}),
    ("Gibdo grab rescue host", 0x48, 0, (185., 0., 180.), 16, 20, {}),
    ("Gibdo walk guest", 0x48, 0, (185., 0., 180.), 15, 18, {}),
    ("Gibdo walk host", 0x48, 0, (185., 0., 180.), 18, 15, {}),
    ("Gibdo walk hit guest", 0x48, 0, (185., 0., 180.), 19, 18, {}),
    ("Gibdo walk hit host", 0x48, 0, (185., 0., 180.), 18, 19, {}),
    ("Gibdo walk masked guest", 0x48, 0, (185., 0., 180.), 17, 18, {}),
    ("Gibdo walk masked host", 0x48, 0, (185., 0., 180.), 18, 17, {}),
    ("Ranch balloon", 0x32, 0, (-580., 265., -1280.), 4, 5, {0x1A6: 1}),
    ("Ranch chicks", 0x3F, 0, (-4782., 132., -1287.), 4, 5, {0x9D: 1}),
    ("Ranch aliens", 0x32, 0, (-580., 265., -1280.), 10, 11, {0x200: 1}),
    ("Temple switch waterfall", 0x46, 0, (0., 100., 300.), 4, 5, {0x21C: 1}),
    ("Temple switch wooden flower", 0x18, 1, (0., -1400., 600.), 4, 5, {0x13D: 1}),
    ("Temple switch pillar sections", 0x1E, 4, (900., 0., 0.), 4, 5, {0x18F: 1}),
    ("Flying pots", 0x1e, 3, (-960., 120., -180.), 4, 5, {TRAP: 1}),
    ("Pirate boats", 0x38, 0, (354., 400., -2168.), 4, 5, {BOAT: 0}),
    ("Laundry Pool", 0x6D, 0, (-1900., -100., 446.), 4, 5, {FAIRY: 1}),
    ("Skulltula grotto", 0x0A, 1, (560., 20., -250.), 4, 5, {0x24: 1, SPIDER: 1}),
    ("Ocean Spider House paintings", 0x25, 2, (-780., 230., -900.), 4, 5, {PAINTING: 4, SPIDER: 7, TOKEN: 6}),
    ("Ocean Spider House", 0x25, 1, (0., -90., -1500.), 4, 5, {SPIDER: 8, TOKEN: 8}),
    ("Ocean Spider House, room master", 0x25, 1, (0., -90., -1500.), 5, 4, {SPIDER: 8, TOKEN: 8}),
    ("Ocean Spider House, both", 0x25, 1, (0., -90., -1500.), 5, 5, {SPIDER: 8, TOKEN: 8}),
    ("Swamp Spider House", 0x24, 2, (-30., 260., -1400.), 4, 5, {HIVE: 4, SPIDER: 4, TOKEN: 3}),
    ("Snowhead Temple icicles", 0x1E, 0, (0., 20., 1400.), 4, 5, {ICICLE: 9}),
    ("Snowhead Temple bubbles", 0x1E, 2, (1000., -380., 400.), 4, 5, {BUBBLE: 2, FAIRY: 1}),
    ("Stone Tower Temple", 0x13, 7, (1290., 20., -2250.), 4, 5, {PILLAR: 1, MIRROR: 3}),
    ("Inverted Stone Tower Temple", 0x15, 1, (0., 20., -1250.), 4, 3, {MINE: 3}),
    ("Mountain Village", 0x4D, 0, (300., 30., -300.), 4, 5, {SNOWBALL: 5}),
    ("Path to Goron Village", 0x5A, 0, (-395., 20., 500.), 4, 5, {SNOWBALL: 13}),
    ("Path to Snowhead", 0x58, 0, (-1400., 980., -1300.), 4, 5, {SNOWBALL: 4}),
    ("Path to Snowhead, broken boulders", 0x58, 0, (-1400., 980., -1300.), 4, 3, {BOULDER: 7}),
    ("Southern Swamp", 0x42, 0, (250., 20., -192.), 4, 5, {LILY: 1, HIVE: 1}),
    ("Goron Shrine", 0x2F, 0, (0., 20., 300.), 4, 5, {CHANDELIER: 3, SIRLOIN: 1}),
    ("Grass grotto", 0x0A, 10, (2398., 20., 987.), 4, 5, {GRASS: 1, HIVE: 1}),
    ("Grass grotto, room master", 0x0A, 10, (2398., 20., 987.), 5, 4, {GRASS: 1, HIVE: 1}),
)


def read_invasion(log):
    """The lines of a game about the invasion: when, both clocks, and each alien as
    (phase, spawn time, x, z) or None."""
    lines = []
    for hour, minute, second, clock, local, active, kills, aliens in re.findall(
            r"\[(\d+):(\d+):([\d.]+)\].*Test invasion clock (\d+) local (\d+) active (\w+) kills (\d+) aliens (.*)", log):
        aliens = [None if alien == "-" else tuple(map(float, alien.split(":"))) for alien in aliens.split()]
        lines.append((int(hour) * 3600 + int(minute) * 60 + float(second), int(clock), int(local), active == "true",
                      int(kills), aliens))
    return lines


def pair_invasion(logs):
    """Lines that both games wrote at the same moment, at most half a frame apart."""
    first, second = map(read_invasion, logs)
    if not first or not second:
        return []
    pairs = [(line, min(second, key=lambda other: abs(other[0] - line[0]))) for line in first]
    return [(a, b) for a, b in pairs if abs(a[0] - b[0]) <= 0.025]


def alien_gaps(pairs):
    """How far apart the two games show each alien that floats in both."""
    return [math.dist(x[2:], y[2:]) for a, b in pairs for x, y in zip(a[5], b[5]) if x and y and x[0] == y[0] == 1]


def run_ranch(args):
    """Exercise ranch practice, the invasion, and the arena's B button."""
    quick = argparse.Namespace(**{**vars(args), "start_delay": 2, "keep": False})
    def pair(name, mode, scene, pos, ready, rewrite=None, beta_pos=None, alpha_form=None, clock=None):
        port = args.server_port + 400 + mode * 2
        alpha = {"DebugEnvironmentTest": mode}
        if alpha_form is not None:
            # The guard test setting loads the debug save in the requested form.
            alpha["DebugGuardTest"] = alpha_form + 1
        _, proxy = run_case(quick, args.repo, name, rewrite, 90, port, port + 1, scene << 9, pos,
                            alpha, {"DebugEnvironmentTest": mode + (mode in (8, 12, 24, 28))},
                            beta_pos=beta_pos, ready=ready, clock=clock)
        logs = proxy.alpha_text, proxy.beta_text
        if args.keep:
            for who, log in zip(("first", "second"), logs):
                with open(os.path.join(tempfile.gettempdir(), "mmo_ranch_%d_%s.log" % (mode, who)), "w") as file:
                    file.write(log)
        return logs
    if not args.scene or "aliens" in args.scene.lower():
        def delay_hit(proxy):
            hit = None
            send_at = 0.0

            def rewrite(packet):
                nonlocal hit, send_at
                row = packet.get("environment")
                if packet["type"] == "ENEMY_HIT" and row and row[1] == "alien":
                    hit = packet
                    send_at = time.monotonic() + 1.3
                    proxy.note("holding the guest's alien hit past its local death animation")
                    return []
                if hit and packet["type"] == "PLAYER_UPDATE" and packet.get("clientId") == 2:
                    if time.monotonic() >= send_at:
                        delayed, hit = hit, None
                        return [delayed, packet]
                return packet

            return rewrite

        reward = "Test Romani reward dialogue"
        finished = "Test Romani reward finished"
        logs = pair("Ranch invasion", 24, 0x32, (-580., 265., -1280.),
                    lambda a, b: finished in a and finished in b, delay_hit)
        yield all("Test Ranch kills 1" in log for log in logs), "a delayed guest hit counts once on both clients"
        # Once the first invader dies, no stale master snapshot should make it warp back in.
        for who, log in zip(("host", "guest"), logs):
            states = [int(state) for frame, state in re.findall(
                r"Test thing 512 784 .*? frame (\d+) state (\d+)", log) if 100 <= int(frame) <= 140]
            yield bool(states) and states[-1] == 3 and 1 not in states, f"the {who} sees one alien death ({states})"
        yield all(reward in log for log in logs), "both clients reach Romani's reward dialogue after the defense"
        yield all(finished in log for log in logs), "both clients finish the reward and return to the ranch"
    def clock_time(hour, minute):
        return (hour * 60 + minute) * 0x10000 // (24 * 60)
    if not args.scene or "clock" in args.scene.lower():
        # The start of the invasion stops the clock of each game for the cutscene, but not the one of the server.
        end = clock_time(2, 52)
        logs = pair("Invasion clock", 26, 0x32, (-580., 265., -1280.),
                    lambda a, b: all(any(line[1] >= end for line in read_invasion(log)[-3:]) for log in (a, b)),
                    clock=(1, clock_time(2, 27)))
        pairs = [(a, b) for a, b in pair_invasion(logs) if a[3] and b[3]]
        gaps = alien_gaps(pairs)
        local = max((abs(a[2] - b[2]) for a, b in pairs), default=0)
        # One frame is 3 units of the clock, and about as far on the path.
        yield len(gaps) > 500 and max(gaps) <= 12, (
            "both games show the aliens in the same place (at most %.0f apart in %d looks, game clocks %d apart)" %
            (max(gaps, default=-1), len(gaps), local))
        for who, log in zip(("host", "guest"), logs):
            clocks = [line[1] for line in read_invasion(log)]
            steps = [b - a for a, b in zip(clocks, clocks[1:])]
            yield bool(steps) and min(steps) >= 0 and max(steps) <= 20, (
                "the aliens of the %s move without jumps (steps of %d to %d)" %
                (who, min(steps, default=-1), max(steps, default=-1)))
    if not args.scene or "late" in args.scene.lower():
        defended = "Test invasion defended true"
        def hold_aliens(proxy):
            """The host hears nothing about the aliens until 9 seconds after its return."""
            seen = until = None

            def rewrite(packet):
                nonlocal seen, until
                now = time.monotonic()
                if packet["type"] == "PLAYER_UPDATE" and packet.get("clientId") == 1:
                    # Nothing is sent while nobody else is in the scene.
                    if seen is not None and now - seen > 3 and until is None:
                        until = now + 9
                        proxy.note("the host is back, holding the aliens for 9 s")
                    seen = now
                if packet["type"] == "ENEMY_UPDATE" and packet.get("clientId") == 2 and (until is None or now < until):
                    packet.pop("environment", None)
                return packet

            return rewrite
        logs = pair("Late for the invasion", 28, 0x32, (-580., 265., -1280.),
                    lambda a, b: defended in a and defended in b, hold_aliens, clock=(1, clock_time(3, 34)))
        # The host comes back after 3:50, when the aliens that it knows would have reached the barn.
        late = [(a, b) for a, b in pair_invasion(logs) if a[1] >= clock_time(3, 55) and b[3]]
        joined = [(a, b) for a, b in late if a[3]]
        yield ("Late for the invasion, waits" in logs[0] and "Nobody defends" not in logs[0] and
               bool(joined)), "the host joins the invasion after 3:50, however long the aliens take to arrive"
        yield bool(joined) and all(a[4] == b[4] == 8 for a, b in joined), "both games count the same kills"
        yield bool(joined) and all([x and x[1] for x in a[5]] == [y and y[1] for y in b[5]]
                                   for a, b in joined[10:]), "both games have the same spawn times"
        gaps = alien_gaps(joined)
        yield len(gaps) > 100 and max(gaps) <= 12, (
            "both games show the aliens in the same place (at most %.0f apart in %d looks)" %
            (max(gaps, default=-1), len(gaps)))
        yield bool(re.search(r'Environment send .*"ranchResult",1', logs[0])), "the host runs the end of the defense"
        yield all(defended in log for log in logs), "the defense ends for both players"
    if not args.scene or "effects" in args.scene.lower():
        logs = pair("Great Bay movement", 14, 0x34, (-200., 83., 4100.),
                    lambda a, b: all("Test frame 200" in log for log in (a, b)))
        yield all(re.search(r"Test prints own \d+ remote [1-9]", log) for log in logs), "remote footprints on sand"
        yield all(re.search(r"Test movement .* ears -?[1-9]", log) for log in logs), "animated Bunny Hood"
        yield all(re.search(r"Test movement .* bubbles [1-8]", log) for log in logs), "remote underwater bubbles"
        yield all(re.search(r"Test movement .* splash [1-9]", log) for log in logs), "remote water entry splash"
    if not args.scene or "zora" in args.scene.lower():
        logs = pair("Zora water entry", 14, 0x34, (-200., 83., 4100.),
                    lambda a, b: all("Test frame 200" in log for log in (a, b)), alpha_form=2)
        yield ("Test water entry form 2" in logs[0] and
               bool(re.search(r"Test movement .* bubbles [1-8]", logs[1]))), "remote Zora bubbles"
    if not args.scene or "form" in args.scene.lower():
        logs = pair("Practice form check", 8, 0x32, (-580., 265., -1280.),
                    lambda a, b: "Test frame 100" in b, alpha_form=3)
        yield ("Practice blocked, human false" in logs[1] and
               not any("Test practice layer 1" in log for log in logs)), "a nearby Deku prevents practice"
    if not args.scene or "distance" in args.scene.lower():
        logs = pair("Distant Zora", 8, 0x32, (0., 500., 0.),
                    lambda a, b: re.search(r"Test practice layer 1 .*frame 60", b) or "Practice blocked" in b,
                    alpha_form=2, beta_pos=(-580., 265., -1280.))
        yield ("Test practice layer 1" in logs[1] and
               "Test practice layer 1" not in logs[0]), "a distant Zora stays behind without blocking practice"
    if not args.scene or "timeout" in args.scene.lower():
        def no_reply(packet):
            packet.pop("practiceReady", None)
            return packet
        logs = pair("Unconfirmed rider", 8, 0x32, (-580., 265., -1280.),
                    lambda a, b: "Practice blocked" in b or "Test practice layer 1" in b, lambda proxy: no_reply)
        yield ("Practice blocked, human true waiting true" in logs[1] and
               not any("Test practice layer 1" in log for log in logs)), "missing confirmation cancels practice"
    if not args.scene or "practice" in args.scene.lower():
        def returned(log):
            return re.search(r"Test practice layer 0 spawn 1 .*frame 100", log)
        logs = pair("Practice", 8, 0x32, (-580., 265., -1280.), lambda a, b: returned(a) and returned(b))
        yield all(re.search(r"Test practice layer [1-9].*score 10 ", log) for log in logs), "both riders scored ten"
        yield all(returned(log) for log in logs), "both riders returned to Romani"
        yield "Showing the conversation of client 2" in logs[0], "the observer sees Romani's conversation"
        yield (not re.search(r"spawn 1 .*talk true", logs[0]) and
               bool(re.search(r"spawn 1 .*talk true", logs[1]))), "only the initiator takes the retry prompt"
    if not args.scene or "sword" in args.scene.lower():
        logs = pair("Twinmold sword", 12, 0x33, (0., 60., 0.),
                    lambda a, b: all("Test sword swing" in log for log in (a, b)))
        yield "Test sword empty B" in logs[1] and all("Test sword swing" in log for log in logs), (
            "both clients swing a sword in Twinmold's Lair, including the guest with a cleared B slot")


def run_ride(args):
    """Cremia's milk run with two players on one cart: one game runs the chase, and both get the same end."""
    start, skip, hits, late_shots = 32, 2048, 4096, 8192
    won, lost = 0x3E60 >> 9, 0x6480 >> 9
    circus_leader = 8
    scenarios = (("Won ride", hits, True), ("Lost ride", 0, False), ("Frozen game", 0, False), ("Mask", 0, True),
                 ("Late shots", late_shots, True))

    def rides(log):
        rows = []
        # Nobody runs the chase once the result is there.
        for line in log.split("Cart: the ride ")[0].splitlines():
            row = re.search(r"Cart: type (\d) stage (\d) run by (\d+) \(this is (\d+)\), pots (\d) (\d) (\d), at (.*), "
                            r"bandits (.*) and (.*), player (.*), others (\d+)", line)
            if row:
                numbers = tuple(map(int, row.groups()[:7]))
                places = [tuple(map(float, text.split())) for text in row.groups()[7:11]]
                rows.append((log_time(line), *numbers[:4], numbers[4:7], places, int(row[12])))
        return [row for row in rows if row[1] == 3 and row[2] == 3]

    def scenes(log):
        return [int(row) for row in re.findall(r"Scene changed to (\d+):", log)]

    def play(number):
        name, bits, is_won = scenarios[number]
        port = args.server_port + 440 + number * 2
        proxies, frozen = [], []

        def rewriter(proxy):
            proxies.append(proxy)

            def rewrite(packet):
                if name == "Mask" and packet.get("type") == "PLAYER_UPDATE" and "cart" in packet:
                    packet["mask"] = circus_leader
                return packet
            return rewrite

        def ready(*logs):
            if name == "Frozen game" and not frozen:
                for index, log in enumerate(logs):
                    rows = rides(log)
                    if len(rows) > 12 and rows[-1][3] == rows[-1][4]:
                        frozen.append(index)
                        signal_game(proxies[0].processes[1 + index], signal.SIGSTOP)
            left = [log for index, log in enumerate(logs) if index not in frozen]
            return all(re.search("Cart: the ride .*(won|lost)", log) and scenes(log)[-1:] != [0x6A] for log in left)

        run_case(quick, args.repo, name, rewriter, 140, port, port + 1, SOUTH_CLOCK_TOWN_ENTRANCE,
                 (0., 0., 0.),
                 # The player who starts the ride runs the chase. Only the other one shoots late.
                 {"DebugStoryTest": start | skip | (bits & ~late_shots)}, {"DebugStoryTest": skip | bits}, ready=ready,
                 clock=(2, 0xC400))  # Cremia leaves in the second evening
        logs = proxies[0].alpha_text, proxies[0].beta_text
        if args.keep:
            for who, log in zip(("first", "second"), logs):
                with open(os.path.join(tempfile.gettempdir(), "mmo_ride_%d_%s.log" % (number, who)), "w") as file:
                    file.write(log)
        rows = [rides(log) for log in logs]
        if not all(rows):
            yield False, name + ": both players are in the chase"
            return
        yield abs(rows[0][0][0] - rows[1][0][0]) < 3, name + ": the chase starts at the same time for both"
        owners = [{row[3] for row in side} for side in rows]
        if name == "Frozen game":
            yield len(frozen) == 1, name + ": the game that runs the chase stops"
            if not frozen:
                return
            side, before = rows[1 - frozen[0]], rows[frozen[0]][-1]
            yield side[-1][3] == side[-1][4] != before[4], name + ": the other game takes the chase over"
            after = [row for row in side if row[0] > before[0] + 4]
            gaps = [math.dist(a[6][0], b[6][0]) for a, b in zip(after, after[1:])]
            yield len(gaps) > 20 and min(gaps) > 60, "%s: the cart goes on (%d s)" % (name, len(gaps))
            yield all(new <= old for new, old in zip(side[-1][5], before[5])), (
                "%s: no pot is whole again (%s, %s)" % (name, before[5], side[-1][5]))
        else:
            yield owners[0] == owners[1] and len(owners[0]) == 1, name + ": one game runs the chase"
            yield all(row[7] == 1 for side in rows for row in side[2:]), name + ": each player has the other on the cart"

            def gap(which):
                """The largest distance between the two games, at the same moment."""
                worst = 0.0
                for row in rows[0][3:]:
                    for old, new in zip(rows[1], rows[1][1:]):
                        if old[0] <= row[0] <= new[0] < old[0] + 2:
                            part = (row[0] - old[0]) / (new[0] - old[0])
                            place = [a + (b - a) * part for a, b in zip(old[6][which], new[6][which])]
                            worst = max(worst, math.dist(place, row[6][which]))
                return worst
            yield gap(0) < 60, "%s: the cart is at the same place (%.0f apart at most)" % (name, gap(0))
            yield rows[0][-1][5] == rows[1][-1][5], "%s: the same pots %s" % (name, rows[0][-1][5])
        if name == "Late shots":
            # The news of these hits comes when the bandit has already reached the pots.
            shot = len(re.findall(r"Cart: hit bandit \d at place 3 ", logs[1]))
            back = len(re.findall(r"Cart: counted a hit on bandit \d at place (?:8|10) from 15, 40 frames", logs[0]))
            yield shot > 5 and back >= shot - 1, "%s: each hit knocks the bandit back (%d of %d)" % (name, back, shot)
        if name in ("Won ride", "Mask", "Late shots"):
            yield rows[0][-1][5] == (4, 4, 4), name + ": no pot is damaged"
        for index, log in enumerate(logs):
            if index in frozen:
                continue
            ends = set(re.findall("Cart: the ride .*(won|lost)", log))
            yield ends == {"won" if is_won else "lost"}, "%s: player %d %s (%s)" % (
                name, index + 1, "wins" if is_won else "loses", ends)
            after = scenes(log)[-1]
            yield after == ENTRANCE_SCENES[won if is_won else lost], "%s: player %d leaves the track (%d)" % (
                name, index + 1, after)

    # The scenes of Milk Road and Romani Ranch, by the scene part of the entrance.
    ENTRANCE_SCENES = {won: 0x22, lost: 0x35}
    quick = argparse.Namespace(**{**vars(args), "start_delay": 2, "keep": False})
    chosen = [i for i, row in enumerate(scenarios) if not args.scene or args.scene.lower() in row[0].lower()]
    with ThreadPoolExecutor(len(scenarios)) as pool:
        for results in pool.map(lambda number: list(play(number)), chosen):
            yield from results


def run_kafei(args):
    """Sakon's Hideout with two players: together from the start, a player who comes in late, and a lost mask."""
    kafei, belt_object, baba, wolf = 345, 563, 51, 236
    ikana, hideout, hideout_entrance = 0x13, 0x4F, 0x4C << 9
    lost, saved = 0x20, 0x40
    fast_switch = 0x46
    scenarios = ("Hideout together", "Hideout late", "Hideout lost")

    def play(number):
        name = scenarios[number]
        port = args.server_port + 480 + number
        root = tempfile.mkdtemp(prefix="mmo_kafei_")
        with open(os.path.join(root, "state.json"), "w") as file:
            json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": 3, "time": 0xCD00}}}, file)
        server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state",
                                   os.path.join(root, "state.json")], stdin=subprocess.PIPE,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        homes = [os.path.join(root, who) for who in ("alpha", "beta")]
        games = []

        def state(index):
            rows = [line for line in read_game_log(homes[index]).splitlines() if "Quest state {" in line]
            return json.loads(rows[-1].split("Quest state ", 1)[1]) if rows else None

        def tell(index, *lines):
            with open(os.path.join(homes[index], "mmonline_test_commands.txt"), "a") as file:
                file.write("".join(line + "\n" for line in lines))

        def until(check, seconds):
            end = time.time() + seconds
            while time.time() < end:
                try:
                    if check():
                        return True
                except (TypeError, IndexError):
                    pass  # no state yet
                time.sleep(0.4)
            return False

        def belt(index):
            """The place of the Sun's Mask, or None when it is gone."""
            return next((row[3][2] for row in state(index)["actors"] if row[0] == belt_object and row[5][0] == 1), None)

        def enter(who):
            for index in who:
                tell(index, "flag 0x3308 1", "warp %d" % hideout_entrance)
            until(lambda: all(state(index)["scene"] == hideout for index in who), 20)
            time.sleep(2)
            for index in who:
                tell(index, "pos 0 0 500", "yaw -32768")
            time.sleep(1)
            for index in who:
                tell(index, "press 0x8000 3")
            return until(lambda: all(state(index)["room"] == 1 for index in who), 10)

        def settle(who, actor, seconds=32):
            """Presses A through the texts until everybody is in control of Link (0) or of Kafei."""
            def is_free():
                free = True
                for index in who:
                    now = state(index)
                    if now["cs"][0] != -1 or now["text"][0]:
                        tell(index, "press 0x8000 2")
                        free = False
                    elif now["player"][0] != actor:
                        free = False
                return free
            time.sleep(1.2)
            # Twice, because there is a moment between two parts of the opening.
            return until(lambda: is_free() and (time.sleep(1) or is_free()), seconds)

        try:
            for home, who in zip(homes, ("Alpha", "Beta")):
                prepare_home(args.repo, args.template, home, who, port, ikana_entrance, (0.0, 0.0, 0.0),
                             {"DebugQuestTest": 1})
                with open(home + ".out", "w") as log:
                    games.append(start_game(args, home, os.environ, log, len(games)))
                time.sleep(2)
            if not until(lambda: all(state(index)["scene"] == ikana for index in (0, 1)), 60):
                yield False, name + ": both games start"
                return
            both, first = (0, 1), (0,) if name == "Hideout late" else (0, 1)
            yield enter(first) and settle(first, 0), name + ": the opening ends"
            tell(0, "pos 0 0 182")
            yield settle(first, kafei), name + ": the first switch gives everybody Kafei"
            tell(first[-1], "pos 170 0 -98")
            yield settle(first, 0), name + ": Kafei gives the control back to Link"

            if name == "Hideout late":
                yield enter((1,)) and settle((1,), 0, 8), name + ": the late player is in without the opening"
            yield until(lambda: max(belt(0), belt(1)) < 0 and abs(belt(0) - belt(1)) < 25, 15), (
                "%s: the mask is at the same place (%s, %s)" % (name, belt(0), belt(1)))

            if name == "Hideout lost":
                end = time.time() + 75
                while time.time() < end and not all(state(index)["flags"] & lost for index in both):
                    tell(1, "switch %d 1" % fast_switch)
                    time.sleep(2)
                yield all(state(index)["flags"] & lost for index in both), name + ": the mask is lost for both"
                yield not any(state(index)["flags"] & saved for index in both), name + ": and saved for nobody"
                return

            steps = (("pos -170 0 -100", baba, 1, "pos 290 0 -546"), ("pos -170 0 -400", baba, 2, "pos 290 0 -754"),
                     ("pos -170 0 -700", wolf, 1, "pos 165 0 -1083"))
            for row, (link, enemy, count, switch) in enumerate(steps):
                tell(0, link)
                time.sleep(1)
                tell(0, *["kill %d" % enemy] * count)
                ok = settle(both, kafei, 12)
                places = [next(r[3][2] for r in state(index)["actors"] if r[0] == kafei) for index in both]
                yield ok and abs(places[0] - places[1]) < 330, "%s: both play Kafei in row %d (%s)" % (
                    name, row + 1, places)
                tell(1, switch)
                yield settle(both, 0, 12), "%s: both play Link after row %d" % (name, row + 1)
            tell(1, "pos -170 0 -1000")
            time.sleep(1)
            tell(1, "pos -130 0 -1083")
            yield until(lambda: all(state(index)["flags"] & saved for index in both), 8), (
                name + ": the mask is saved for both")
            settle(both, 0, 25)
            yield until(lambda: all(state(index)["scene"] == ikana for index in both), 25), name + ": both are back in Ikana"
            events = [bytes.fromhex(state(index)["events"]) for index in both]
            yield all(row[51] & 0x20 and not row[90] & 2 for row in events), name + ": Kafei goes back to town"
        finally:
            for number in (signal.SIGTERM, signal.SIGKILL if os.name != "nt" else signal.SIGTERM):
                for game in games:
                    signal_game(game, number)
                time.sleep(1)
            server.terminate()

    ikana_entrance = (0x10 << 9) | (6 << 4)
    chosen = [i for i, name in enumerate(scenarios) if not args.scene or args.scene.lower() in name.lower()]
    with ThreadPoolExecutor(len(scenarios)) as pool:
        for results in pool.map(lambda number: list(play(number)), chosen):
            yield from results


def run_leaving(args):
    """One player finishes with a character. The other one, who stays in the scene, sees the same as after a reload."""
    kamaro, frog, mayor, guard, viscen, soldier = 0x27A, 0x22, 0x26F, 0x281, 0x26C, 0x26D
    field, laundry_pool, residence, east = 0x2A << 9, 0x6D << 9, 0x00 << 9, 0x69 << 9
    kamaro_gone, frog_gone, meeting_over, mayor_paid, code_known = 0x5204, 0x2102, 0x3F80, 0x3C10, 0x4980
    don_gero, couple = 0x0D, 0x0A
    # The name, the entrance, the time, the player who does it, and what that player does.
    pairs = (
        (("Kamaro, healed by the first player", field, "1 2:00", 0, kamaro_gone),
         ("Kamaro, healed by the second player", field, "2 2:00", 1, kamaro_gone)),
        (("the frog of the Laundry Pool", laundry_pool, "1 10:00", 1, frog_gone),
         ("the guard of the hideout", east, "1 10:00", 1, code_known)),
        (("the mayor's office", residence | 1 << 4, "1 11:00", 0, meeting_over),
         ("the mayor's hall", residence, "2 11:00", 0, meeting_over)))

    def play(number):
        port = args.server_port + 460 + number
        root = tempfile.mkdtemp(prefix="mmo_leaving_")
        with open(os.path.join(root, "state.json"), "w") as file:
            json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": 1, "time": 0x8000}}}, file)
        server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state",
                                   os.path.join(root, "state.json")], stdin=subprocess.PIPE,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        homes = [os.path.join(root, who) for who in ("alpha", "beta")]
        games = []

        def state(index):
            rows = [line for line in read_game_log(homes[index]).splitlines() if "Quest state {" in line]
            return json.loads(rows[-1].split("Quest state ", 1)[1]) if rows else None

        def tell(index, *lines):
            with open(os.path.join(homes[index], "mmonline_test_commands.txt"), "a") as file:
                file.write("".join(line + "\n" for line in lines))

        def until(check, seconds):
            end = time.time() + seconds
            while time.time() < end:
                try:
                    if check():
                        return True
                except (TypeError, StopIteration):
                    pass  # no state yet, or not there
                time.sleep(0.4)
            return False

        def is_on(index, event):
            return bool(bytes.fromhex(state(index)["events"])[event >> 8] & event & 0xFF)

        def is_free(index):
            now = state(index)
            if now["text"][0] or now["cs"][0] != -1:
                tell(index, "press 0x8000 2")
                return False
            return True

        def characters(index):
            """The visible NPCs without the other player, with their number."""
            return sorted((row[0], row[1]) for row in state(index)["actors"] if row[2] == 4 and row[0] and row[4])

        def place(index, actor):
            return next(row[3] for row in state(index)["actors"] if row[0] == actor)

        def talk_to_mayor(index):
            """The first text that he has for this player."""
            tell(index, "to %d 80" % mayor)
            time.sleep(1.5)
            tell(index, "press 0x8000 3")
            until(lambda: state(index)["text"][0], 4)
            text = state(index)["text"][1]
            until(lambda: is_free(index), 20)
            return text

        def reload(index, entrance):
            tell(index, "warp %d" % entrance)
            time.sleep(5)
            until(lambda: is_free(index), 10)
            time.sleep(1)

        try:
            for home, who in zip(homes, ("Alpha", "Beta")):
                prepare_home(args.repo, args.template, home, who, port, 0xD800, (0.0, 0.0, 0.0), {"DebugQuestTest": 1})
                with open(home + ".out", "w") as log:
                    games.append(start_game(args, home, os.environ, log, len(games)))
                time.sleep(2)
            if not until(lambda: state(0) and state(1), 60):
                yield False, "leaving %d: both games start" % number
                return
            time.sleep(4)
            tell(0, "item 0")  # the Ocarina, or Termina Field is the empty one of the first cycle
            time.sleep(1)
            for name, entrance, clock, who, event in pairs[number]:
                other = 1 - who
                server.stdin.write(("/settime %s\n" % clock).encode())
                server.stdin.flush()
                tell(0, "flag %d 0" % event)
                time.sleep(2.5)
                for index in (0, 1):
                    tell(index, "warp %d" % entrance)
                time.sleep(5)
                until(lambda: all([is_free(0), is_free(1)]), 15)
                time.sleep(2)
                before = characters(other)
                start = place(other, guard) if event == code_known else None

                if event == kamaro_gone:
                    tell(who, "to %d 90" % kamaro)
                    time.sleep(1.5)
                    tell(who, "ocarina 3 7")
                elif event == frog_gone:
                    tell(who, "mask %d" % don_gero, "to %d 40" % frog)
                    time.sleep(1.5)
                    tell(who, "press 0x8000 3")
                elif event == meeting_over and "office" in name:
                    tell(who, "mask %d" % couple, "to %d 80" % mayor)
                    time.sleep(1.5)
                    tell(who, "press 0x8000 3")
                else:
                    tell(who, "flag %d 1" % event)
                time.sleep(1.5)

                def is_done():
                    is_free(who)
                    return is_on(other, event)

                yield until(is_done, 60), name + ": the quest step is done"
                if "office" in name:
                    until(lambda: is_free(who) and is_on(other, mayor_paid), 25)
                time.sleep(6)
                if event == code_known:
                    now = place(other, guard)
                    moved = abs(now[0] - start[0]) + abs(now[2] - start[2])
                    yield moved > 35, "%s: he stands aside for the other player (%d)" % (name, moved)
                    continue
                seen = characters(other)
                text = talk_to_mayor(other) if "office" in name else None
                reload(other, entrance)
                after = characters(other)
                yield before != after and seen == after, "%s: as after a reload (before %s, now %s, reload %s)" % (
                    name, *[["%X:%X" % row for row in rows] for rows in (before, seen, after)])
                if text is not None:
                    again = talk_to_mayor(other)
                    yield text == again, "%s: the mayor says the same (%X, %X)" % (name, text, again)
        finally:
            for number_ in (signal.SIGTERM, signal.SIGKILL if os.name != "nt" else signal.SIGTERM):
                for game in games:
                    signal_game(game, number_)
                time.sleep(1)
            server.terminate()

    with ThreadPoolExecutor(len(pairs)) as pool:
        for results in pool.map(lambda number: list(play(number)), range(len(pairs))):
            yield from results


def run_robbery(args):
    """Sakon robs the lady of the Bomb Shop. Only one player turns the texts, and everybody goes along."""
    sakon, north = 0x237, 0x6B << 9
    ouch, thief, thanks = 0x2A30, 0x2A31, (0x2A32, 0x2A33, 0x2A34, 0x2A35, 0x2A36)
    # The second time the first player is gone in the middle of the text.
    # The third time the first player comes in then, and has no text.
    # Then the first player hangs for a while, does nothing, and nobody has a connection any more.
    names = ("the robbery", "the robbery, the first player leaves", "the robbery, the first player is late",
             "the robbery, the first player hangs", "the robbery, the first player is idle",
             "the robbery, the connection is lost",
             # Only the end: the bag was saved, and she gives the Blast Mask.
             "her thanks", "her thanks, the first player leaves", "her thanks, the first player hangs",
             # Only one player hits Sakon, first with the sword and then with something that kills him.
             "the hit of the first player", "the hit of the second player",
             "the deadly hit of the first player", "the deadly hit of the second player",
             "the hits of both players",
             # Both start it at the same moment, but the clocks of the games are never quite the same.
             "the robbery, the first clock is behind", "the robbery, the second clock is behind",
             # He is at the end of his way in one game, and just before it in the other.
             "the escape in the first game", "the escape in the second game")

    def play(number, skips_story):
        name = names[number] + (", story skipped" if skips_story else "")
        port = args.server_port + 470 + number + 20 * skips_story
        root = tempfile.mkdtemp(prefix="mmo_robbery_")
        with open(os.path.join(root, "state.json"), "w") as file:
            json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": 1, "time": 0x8000}}}, file)
        server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state",
                                   os.path.join(root, "state.json")], stdin=subprocess.PIPE,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        homes = [os.path.join(root, who) for who in ("alpha", "beta")]
        games = []

        def state(index):
            rows = [line for line in read_game_log(homes[index]).splitlines() if "Quest state {" in line]
            return json.loads(rows[-1].split("Quest state ", 1)[1]) if rows else None

        def tell(index, *lines):
            with open(os.path.join(homes[index], "mmonline_test_commands.txt"), "a") as file:
                file.write("".join(line + "\n" for line in lines))

        def until(check, seconds, press=()):
            """Waits, while these players press A all the time."""
            end = time.time() + seconds
            while time.time() < end:
                try:
                    if check():
                        return True
                except (TypeError, StopIteration):
                    pass  # no state yet, or not there
                for index in press:
                    tell(index, "press 0x8000 2")
                time.sleep(0.4)
            return False

        def text(index):
            now = state(index)["text"]
            return now[1] if now[0] else 0

        def place(index):
            return next(row[3] for row in state(index)["actors"] if row[0] == sakon)

        def apart():
            """How far Sakon is from himself in the other game."""
            first, second = place(0), place(1)
            return int(math.hypot(first[0] - second[0], first[2] - second[2]))

        try:
            for home, who in zip(homes, ("Alpha", "Beta")):
                prepare_home(args.repo, args.template, home, who, port, 0xD800, (0.0, 0.0, 0.0), {"DebugQuestTest": 1})
                # With this option a hit on Sakon leads to the lady at once.
                config_path = os.path.join(home, "2ship2harkinian.json")
                with open(config_path) as file:
                    config = json.load(file)
                config["CVars"]["gEnhancements"]["Cutscenes"]["SkipStoryCutscenes"] = int(skips_story)
                with open(config_path, "w") as file:
                    json.dump(config, file)
                with open(home + ".out", "w") as log:
                    games.append(start_game(args, home, os.environ, log, len(games)))
                time.sleep(2)
            if not until(lambda: state(0) and state(1), 60):
                yield False, name + ": both games start"
                return
            time.sleep(4)
            server.stdin.write(b"/settime 1 0:02\n")
            server.stdin.flush()
            time.sleep(1.5)
            if number == 2:
                tell(1, "warp %d" % north)
                yield until(lambda: text(1) == ouch, 45), name + ": the other player sees the first text"
                tell(0, "warp %d" % north)
                until(lambda: False, 7)
                yield state(0)["scene"] == state(1)["scene"], name + ": the first player is there"
                yield until(lambda: text(1) == thief, 8, press=(1,)), name + ": the text goes on"
                yield until(lambda: text(1) == 0, 8, press=(1,)), name + ": and ends"
                yield until(lambda: state(0)["text"][0] == 0 and state(0)["cs"][0] == -1, 8, press=(0,)), (
                    name + ": the first player is free")
                return
            if 6 <= number <= 8:
                for index in (0, 1):
                    # RECOVERED_STOLEN_BOMB_BAG and the Bombers' Notebook, which has a message of its own.
                    tell(index, "flag %d 1" % (33 << 8 | 0x08), "item %d" % 0x6D, "warp %d" % (north | 7 << 4))
                yield until(lambda: text(0) == text(1) == 0x2A34, 45), name + ": she thanks both"
                until(lambda: False, 4, press=(1,))
                yield text(0) == text(1) == 0x2A34, "%s: she waits for the first player (%X, %X)" % (
                    name, text(0), text(1))

                def is_done(index):
                    tell(index, "own")
                    rows = [line for line in read_game_log(homes[index]).splitlines() if "Quest own {" in line]
                    now = state(index)
                    return (rows and 0x47 in json.loads(rows[-1].split("Quest own ", 1)[1])["items"]
                            and not now["text"][0] and now["cs"][0] == -1 and not now["player"][3])

                def finish(index, seconds, press):
                    """Done, and still so after a while: there are moments without a text on the way."""
                    end = time.time() + seconds
                    while until(lambda: is_done(index), end - time.time(), press):
                        if not until(lambda: not is_done(index), 4):
                            return True
                    return False

                if number == 6:
                    yield until(lambda: text(0) == text(1) == 0x2A35, 8, press=(0,)), name + ": both go on together"
                    yield finish(0, 45, (0, 1)), name + ": the first player has the mask and is free"
                    yield finish(1, 20, (0, 1)), name + ": the other one too"
                    return
                signal_game(games[0], signal.SIGKILL if number == 7 else signal.SIGSTOP)
                yield finish(1, 45, (1,)), name + ": the other player has the mask and is free"
                if number == 8:
                    signal_game(games[0], signal.SIGCONT)
                    yield finish(0, 45, (0,)), name + ": the first one has it too after that"
                return
            for index in (0, 1):
                tell(index, "warp %d" % north)
            if number in (14, 15):
                # He starts at 910.
                until(lambda: state(0)["scene"] == state(1)["scene"] == 0x6E and state(0)["time"] >= 780, 45)
                for index in (0, 1):
                    tell(index, "clock %d" % (-40 if index == number - 14 else 40))
            yield until(lambda: text(0) == ouch and text(1) == ouch, 45), name + ": both see the first text"

            # Beta wants to skip it.
            until(lambda: False, 4, press=(1,))
            yield (text(0), text(1)) == (ouch, ouch), "%s: it waits for the first player (%X, %X)" % (
                name, text(0), text(1))
            gap = apart()
            yield gap < 60, "%s: Sakon is at the same place meanwhile (%d apart)" % (name, gap)
            if number == 1:
                for signal_ in (signal.SIGTERM, signal.SIGKILL):
                    signal_game(games[0], signal_)
                    time.sleep(0.5)
                yield until(lambda: text(1) == thief, 12, press=(1,)), name + ": the other player goes on alone"
                yield until(lambda: text(1) == 0, 10, press=(1,)), name + ": and is free"
                return

            if number == 3:
                signal_game(games[0], signal.SIGSTOP)
                yield until(lambda: text(1) == thief, 10, press=(1,)), name + ": the other player goes on"
                signal_game(games[0], signal.SIGCONT)
                yield until(lambda: text(0) == thief or not text(0), 8), name + ": the first one catches up"
                yield until(lambda: not text(0) and not text(1), 12, press=(0, 1)), name + ": both are free"
                time.sleep(1.5)
                gap = apart()
                yield gap < 150, "%s: they chase the same Sakon (%d apart)" % (name, gap)
                return
            if number == 4:
                yield until(lambda: text(1) == thief, 20, press=(1,)), name + ": the other player goes on in the end"
                yield until(lambda: text(0) == thief, 4), name + ": and takes the first one along"
                yield until(lambda: not text(0) and not text(1), 25, press=(1,)), name + ": both are free"
                return
            if number == 5:
                server.kill()
                yield until(lambda: text(1) == thief, 15, press=(1,)), name + ": the second player goes on"
                yield until(lambda: not text(1), 10, press=(1,)), name + ": and is free"
                yield text(0) == ouch, name + ": the first one still reads"
                yield until(lambda: not text(0) and state(0)["cs"][0] == -1, 15, press=(0,)), (
                    name + ": and is free too")
                return

            tell(0, "press 0x8000 3")
            yield until(lambda: text(0) == thief and text(1) == thief, 6), name + ": both see the second text"
            until(lambda: False, 2, press=(1,))
            yield (text(0), text(1)) == (thief, thief), "%s: the second one waits too (%X, %X)" % (
                name, text(0), text(1))
            yield until(lambda: not text(0) and not text(1), 10, press=(0,)), name + ": the first player lets both go"
            if 9 <= number <= 13:
                bag, bomb_bag, dead = 0x264, (33, 0x08), (79, 0x40)

                def saw(index, actor):
                    rows = [line for line in read_game_log(homes[index]).splitlines() if "Quest state {" in line]
                    return any(row[0] == actor for line in rows
                               for row in json.loads(line.split("Quest state ", 1)[1])["actors"])

                def has(index, event):
                    return bool(int(state(index)["events"][event[0] * 2:event[0] * 2 + 2], 16) & event[1])

                hitters = (0, 1) if number == 13 else ((number - 9) % 2,)
                time.sleep(1)
                if number in (11, 12):
                    tell(hitters[0], "hitsakon 0xE")
                    yield until(lambda: has(0, dead) and has(1, dead), 5), name + ": he is dead for both"
                    yield until(lambda: all(not any(row[0] == sakon for row in state(index)["actors"])
                                            for index in (0, 1)), 3), name + ": and gone for both"
                    result = 0x2A33
                else:
                    for index in hitters:
                        if number == 13:
                            tell(index, "hitsakon 0xF")
                    if number != 13:
                        def has_hit():
                            """A real sword, in front of him. He runs, so it can take more than one try."""
                            tell(hitters[0], "to 0x237 60", "press 0x4000 3")
                            return "Sakon is hit" in read_game_log(homes[hitters[0]])
                        yield until(has_hit, 8), name + ": the sword hits him"
                    yield until(lambda: saw(0, bag) and saw(1, bag), 3), "%s: he drops the bag for both (%s, %s)" % (
                        name, saw(0, bag), saw(1, bag))
                    if not skips_story:
                        until(lambda: False, 1.5)
                        try:
                            gap = apart()
                        except StopIteration:
                            gap = -1  # he is gone in one of the games
                        yield 0 <= gap < 150, "%s: they still see the same Sakon (%d apart)" % (name, gap)
                    result = 0x2A34
                until(lambda: result in (text(0), text(1)), 60)
                yield until(lambda: text(0) == text(1) == result, 4), "%s: the lady knows it (%X, %X)" % (
                    name, text(0), text(1))
                if result == 0x2A34:
                    yield has(0, bomb_bag) and has(1, bomb_bag), name + ": the bag is back for both"
                return
            gaps = []
            while len(gaps) < 6:
                try:
                    gaps.append(apart())
                except StopIteration:
                    break
                time.sleep(0.5)
            yield gaps and max(gaps) < 150, "%s: they chase the same Sakon (%s apart)" % (name, gaps)
            if number >= 16:
                tell(number - 16, "sakonend")
                yield until(lambda: text(0) in thanks and text(1) in thanks, 6), (
                    name + ": it ends for both, and the lady talks at once")
                return

            yield until(lambda: text(0) in thanks and text(1) in thanks, 60), name + ": the lady talks to both"
            until(lambda: False, 3, press=(1,))
            yield text(0) == text(1) != 0, "%s: she waits for the first player (%X, %X)" % (name, text(0), text(1))
            yield until(lambda: not text(0) and not text(1), 25, press=(0,)), name + ": both are done with her"
        finally:
            for number_ in (signal.SIGTERM, signal.SIGKILL if os.name != "nt" else signal.SIGTERM):
                for game in games:
                    signal_game(game, number_)
                time.sleep(1)
            server.terminate()

    chosen = [i for i, name in enumerate(names) if not args.scene or args.scene.lower() in name]
    with ThreadPoolExecutor(3) as pool:
        # The option only matters for a hit.
        runs = [(number, False) for number in chosen] + [(number, True) for number in chosen if 9 <= number <= 13 or not number]
        for results in pool.map(lambda run: list(play(*run)), runs):
            yield from results


def run_texts(args):
    """The rules of a shared scene with a text of three pages that ends with a question."""
    question, other = 0x1205, 0x7D5
    port = args.server_port + 560
    root = tempfile.mkdtemp(prefix="mmo_texts_")
    with open(os.path.join(root, "state.json"), "w") as file:
        json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": 1, "time": 0x8000}}}, file)
    server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state",
                               os.path.join(root, "state.json")], stdin=subprocess.PIPE,
                              stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    homes = [os.path.join(root, who) for who in ("alpha", "beta")]
    games = []

    def state(index):
        rows = [line for line in read_game_log(homes[index]).splitlines() if "Quest state {" in line]
        return json.loads(rows[-1].split("Quest state ", 1)[1]) if rows else None

    def answers(index):
        return [int(line.rsplit(" ", 1)[1]) for line in read_game_log(homes[index]).splitlines()
                if "Quest answer " in line]

    def turned(index):
        """How many pages this player has turned with their own button."""
        return sum("turned here" in line for line in read_game_log(homes[index]).splitlines())

    def tell(index, *lines):
        with open(os.path.join(homes[index], "mmonline_test_commands.txt"), "a") as file:
            file.write("".join(line + "\n" for line in lines))

    def until(check, seconds, press=()):
        end = time.time() + seconds
        while time.time() < end:
            if check():
                return True
            for index in press:
                tell(index, "press 0x8000 2")
            time.sleep(0.4)
        return False

    def wait(seconds, press=()):
        until(lambda: False, seconds, press)

    def read_on(index):
        """Turns the pages, but does not answer. The state in the log is up to half a second old."""
        end = time.time() + 15
        while time.time() < end and not is_asked(index):
            tell(index, "press 0x8000 2")
            wait(1.3)

    def is_asked(index):
        """The question is there, and waits for an answer."""
        return state(index)["text"][:3] == [66, question, 4]

    try:
        for home, who in zip(homes, ("Alpha", "Beta")):
            prepare_home(args.repo, args.template, home, who, port, 0xD800, (0.0, 0.0, 0.0), {"DebugQuestTest": 1})
            with open(home + ".out", "w") as log:
                games.append(start_game(args, home, os.environ, log, len(games)))
            time.sleep(2)
        if not until(lambda: state(0) and state(1), 60):
            yield False, "both games start"
            return
        wait(4)
        for index in (0, 1):
            tell(index, "share %d" % question, "share %d" % other, "ask %d" % question)
        wait(6, press=(1,))
        yield turned(1) == 0, "the second player turns no page (%d)" % turned(1)
        read_on(0)
        yield until(lambda: is_asked(0) and is_asked(1), 3), "both come to the question"
        tell(0, "stick 0 -60 3")
        yield until(lambda: state(0)["text"][3] == state(1)["text"][3] == 1, 3), (
            "both see the answer that the first player chooses")
        tell(1, "stick 0 60 3", "press 0x8000 2")
        wait(1.5)
        yield not answers(1) and state(1)["text"][3] == 1, "the second player can not answer"
        tell(0, "press 0x8000 2")
        yield until(lambda: answers(0) == answers(1) == [1], 5), "both have the same answer %s %s" % (
            answers(0), answers(1))

        for index in (0, 1):
            tell(index, "ask %d" % question)
        wait(4, press=(1,))
        yield (len(answers(0)), len(answers(1))) == (1, 1), "the same text again waits again %s %s" % (
            answers(0), answers(1))
        yield until(lambda: answers(0) == answers(1) == [1, 0], 10, press=(0,)), "and ends for both %s %s" % (
            answers(0), answers(1))

        for index in (0, 1):
            tell(index, "ask %d" % question)
        wait(1)
        signal_game(games[1], signal.SIGSTOP)
        read_on(0)
        yield is_asked(0), "the first player reads on alone"
        tell(0, "stick 0 -60 3")
        wait(0.6)
        tell(0, "press 0x8000 2")
        yield until(lambda: len(answers(0)) == 3, 4), "and answers"
        signal_game(games[1], signal.SIGCONT)
        yield until(lambda: answers(1) == answers(0), 8), "the second one catches up, with the same answer %s %s" % (
            answers(0), answers(1))

        before = turned(1)
        tell(1, "ask %d" % question)
        yield until(lambda: len(answers(1)) == 4, 12, press=(1,)) and turned(1) > before, (
            "a player who is alone in it turns it")

        tell(0, "ask %d" % question)
        tell(1, "ask %d" % other)
        yield until(lambda: len(answers(1)) == 5, 12, press=(1,)) and len(answers(0)) == 3, (
            "a player with another text does not wait")
        yield until(lambda: len(answers(0)) == 4, 10, press=(0,)), "and neither does the first one"
    finally:
        for number in (signal.SIGTERM, signal.SIGKILL if os.name != "nt" else signal.SIGTERM):
            for game in games:
                signal_game(game, number)
            time.sleep(1)
        server.terminate()


def run_busy(args):
    """A song of time while the other player rides Epona, reads, and is free again."""
    milk_road, clock_town, milk_road_entrance = 0x22, 0x6F, 0x1F << 9
    riding = 1 << 23
    port = args.server_port + 490
    root = tempfile.mkdtemp(prefix="mmo_busy_")
    with open(os.path.join(root, "state.json"), "w") as file:
        json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": 1, "time": 0x8000}}}, file)
    server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state",
                               os.path.join(root, "state.json")], stdin=subprocess.PIPE,
                              stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    homes = [os.path.join(root, who) for who in ("alpha", "beta")]
    games = []

    def states(index):
        return [json.loads(line.split("Quest state ", 1)[1])
                for line in read_game_log(homes[index]).splitlines() if "Quest state {" in line]

    def tell(index, *lines):
        with open(os.path.join(homes[index], "mmonline_test_commands.txt"), "a") as file:
            file.write("".join(line + "\n" for line in lines))

    def until(check, seconds):
        end = time.time() + seconds
        while time.time() < end:
            try:
                if check():
                    return True
            except IndexError:
                pass  # no state yet
            time.sleep(0.4)
        return False

    def refused(song, reason):
        """Alpha plays the song. True when only Alpha hears why nothing happens."""
        seen = len(states(1))
        notices = [read_game_log(home).count("Notice: song refused") for home in homes]
        tell(0, "song %d" % song)
        ok = until(lambda: "song refused, 1 busy (%s): Beta" % reason in read_game_log(homes[0]), 5)
        time.sleep(2)
        now = [read_game_log(home).count("Notice: song refused") for home in homes]
        asked = any(0x1B8A <= state["text"][1] <= 0x1B8D or 0x7050 <= state["text"][1] <= 0x7060
                    for state in states(1)[seen:] if state["text"][0])
        return ok and not asked and now == [notices[0] + 1, notices[1]] and states(0)[-1]["text"][0] == 0

    try:
        for home, who in zip(homes, ("Alpha", "Beta")):
            prepare_home(args.repo, args.template, home, who, port, milk_road_entrance, (-2914.0, 1.0, 1276.0),
                         {"DebugQuestTest": 1})
            with open(home + ".out", "w") as log:
                games.append(start_game(args, home, os.environ, log, len(games)))
            time.sleep(2)
        if not until(lambda: all(states(index)[-1]["scene"] == milk_road for index in (0, 1)), 60):
            yield False, "both games start"
            return
        tell(1, "ride", "warp %d" % milk_road_entrance)
        yield until(lambda: states(1)[-1]["player"][3] & riding, 20), "Beta rides Epona"
        time.sleep(4)
        for song, name in enumerate(("Song of Time", "Song of Double Time", "Inverted Song of Time")):
            yield refused(song, "horse"), "the %s waits while Beta rides" % name

        end = time.time() + 12
        while time.time() < end and states(1)[-1]["player"][3] & riding:
            tell(1, "press 0x8000 3")
            time.sleep(1.5)
        yield not states(1)[-1]["player"][3] & riding, "Beta gets off"
        tell(1, "text 0x1b95")
        time.sleep(3.5)
        yield refused(0, "talk"), "the Song of Time waits while Beta reads"
        tell(1, "press 0x8000 3")
        time.sleep(2)

        # As after a ride into this scene. The new cycle must not put Beta back on the horse.
        tell(1, "ride")
        tell(0, "song 0")
        yield until(lambda: states(1)[-1]["text"][0] and states(1)[-1]["text"][1] == 0x1B8A, 8), "a free Beta is asked"

        def back():
            for index in (0, 1):
                if states(index)[-1]["text"][0]:
                    tell(index, "press 0x8000 2")
            return all(states(index)[-1]["scene"] == clock_town and states(index)[-1]["day"] == 1 and
                       not states(index)[-1]["text"][0] and states(index)[-1]["cs"][0] == -1 for index in (0, 1))

        yield until(back, 45), "both start the new cycle"
        time.sleep(1)
        yield not any(states(index)[-1]["player"][3] & riding for index in (0, 1)), "both on foot in Clock Town"
    finally:
        for number in (signal.SIGTERM, signal.SIGKILL if os.name != "nt" else signal.SIGTERM):
            for game in games:
                signal_game(game, number)
            time.sleep(1)
        server.terminate()


def run_cycle(args):
    """Every flag of the story and of the scenes across a new cycle, for a player who is there, one whose scene
    loads at the wrong moment, and one who has no connection."""
    clock_town, clock_town_entrance = 0x6F, 0x6C << 9
    # Without the first visit of Clock Town, which would keep the players busy. The option turns two flags on as
    # soon as the town loads (SkipGateGuards.cpp, SkipDekuSalesman.cpp).
    skips = {"SkipMiscInteractions": 1, "SkipStoryCutscenes": 1}
    set_by_skips = {"event 12:20", "event 73:04"}

    def play(name, offset, steps):
        port = args.server_port + 520 + offset
        root = tempfile.mkdtemp(prefix="mmo_cycle_")
        with open(os.path.join(root, "state.json"), "w") as file:
            json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": 1, "time": 0x5555}}}, file)
        server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state",
                                   os.path.join(root, "state.json")], stdin=subprocess.PIPE,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        homes = [os.path.join(root, who) for who in ("alpha", "beta")]
        games = []

        class Pair:
            frozen = set()

            @staticmethod
            def log(index):
                return read_game_log(homes[index])

            def state(self, index):
                lines = [line for line in self.log(index).splitlines() if "Quest state {" in line]
                return json.loads(lines[-1].split("Quest state ", 1)[1])

            @staticmethod
            def tell(index, *lines):
                with open(os.path.join(homes[index], "mmonline_test_commands.txt"), "a") as file:
                    file.write("".join(line + "\n" for line in lines))

            def until(self, check, seconds, answer=False):
                end = time.time() + seconds
                while time.time() < end:
                    try:
                        for index in {0, 1} - self.frozen if answer else ():
                            if self.state(index)["text"][0]:
                                self.tell(index, "press 0x8000 2")
                        if check():
                            return True
                    except IndexError:
                        pass  # no state yet
                    time.sleep(0.4)
                return False

            def flags(self, index):
                seen = self.log(index).count("flags of the cycle")
                self.tell(index, "cycleflags")
                self.until(lambda: self.log(index).count("flags of the cycle") > seen, 5)
                flags = json.loads(re.findall(r"flags of the cycle: (\[.*\])", self.log(index))[-1])
                return [flag for flag in flags if flag not in set_by_skips]

            def sing(self):
                """True when everybody who can is in the new cycle."""
                self.tell(0, "song 0")
                here = {0, 1} - self.frozen
                return (self.until(lambda: all(self.state(i)["scene"] == 8 for i in here), 15, True) and
                        self.until(lambda: all(self.state(i)["scene"] == clock_town and self.state(i)["day"] == 1 and
                                               not self.state(i)["text"][0] and self.state(i)["cs"][0] == -1
                                               for i in here), 45, True))

            def freeze(self, index, on):
                signal_game(games[index], signal.SIGSTOP if on else signal.SIGCONT)
                (self.frozen.add if on else self.frozen.discard)(index)

        pair = Pair()
        try:
            for home, who in zip(homes, ("Alpha", "Beta")):
                prepare_home(args.repo, args.template, home, who, port, clock_town_entrance, (0.0, 0.0, 0.0),
                             {"DebugQuestTest": 1})
                path = os.path.join(home, "2ship2harkinian.json")
                with open(path) as file:
                    config = json.load(file)
                config["CVars"].setdefault("gEnhancements", {}).setdefault("Cutscenes", {}).update(skips)
                with open(path, "w") as file:
                    json.dump(config, file)
                with open(home + ".out", "w") as log:
                    games.append(start_game(args, home, os.environ, log, len(games)))
                time.sleep(2)
            if not pair.until(lambda: all(pair.state(index)["scene"] == clock_town for index in (0, 1)), 60):
                return [(False, "%s: both games start" % name)]
            time.sleep(2)
            return [(ok, "%s: %s" % (name, message)) for ok, message in steps(pair)]
        finally:
            for number in (signal.SIGCONT, signal.SIGTERM, signal.SIGKILL):
                for game in games:
                    signal_game(game, number)
                time.sleep(0 if number == signal.SIGCONT else 1)
            server.terminate()

    def there(pair):
        pair.tell(1, "allflags")
        time.sleep(4)
        yield all(len(pair.flags(index)) > 500 for index in (0, 1)), "every flag is on for both"
        yield pair.sing(), "both start the new cycle"
        time.sleep(2)
        left = [pair.flags(index) for index in (0, 1)]
        yield not any(left), "nothing of the old cycle is left (%s)" % str(left)[:200]

    def interrupted(pair):
        pair.tell(0, "allflags")
        time.sleep(4)
        pair.tell(0, "song 0")
        pair.until(lambda: pair.state(1)["text"][0], 8)
        time.sleep(1)
        pair.tell(1, "press 0x8000 2")
        time.sleep(0.6)
        pair.tell(0, "press 0x8000 2")
        # The scenes load as the vote passes, so the new cycle does not get to start.
        for _ in range(3):
            for index in (0, 1):
                pair.tell(index, "warp %d" % clock_town_entrance)
            time.sleep(0.15)
        yield pair.until(lambda: any("The new cycle got lost" in pair.log(index) for index in (0, 1)), 15, True), (
            "a scene that loads takes the new cycle away")
        yield pair.until(lambda: all(pair.log(index).count("Time song done") for index in (0, 1)), 45, True), (
            "both start it again")
        time.sleep(3)
        left = [pair.flags(index) for index in (0, 1)]
        yield not any(left), "nothing of the old cycle is left (%s)" % str(left)[:200]

    def away(pair):
        pair.tell(1, "allflags")
        time.sleep(4)
        pair.freeze(1, True)
        time.sleep(22)  # the server gives up after 20
        yield pair.sing(), "the others start a new cycle without the player"
        pair.freeze(1, False)
        yield pair.until(lambda: "missed a new cycle" in pair.log(1), 25), "the player comes back and hears of it"
        time.sleep(2)
        left = [pair.flags(index) for index in (0, 1)]
        yield not any(left), "nothing of the old cycle is left (%s)" % str(left)[:200]

    cases = [("Together", 0, there), ("Interrupted", 5, interrupted), ("Away", 10, away)]
    if args.scene:
        cases = [case for case in cases if args.scene.lower() in case[0].lower()]
    with ThreadPoolExecutor(len(cases) or 1) as pool:
        for results in pool.map(lambda case: play(*case), cases):
            yield from results


def run_things(args):
    """One player breaks, kills, cuts and takes things. The other one must see the same."""
    done, frames = "Test frame 300", range(20, 301, 20)
    # A few frames pass before a hit arrives, so the two may differ for one or two samples.
    # A fairy flies around the player who caught it for 80 frames, and is gone for the other.
    max_differences = {FAIRY: 5}
    moving = (BOULDER, ICE, CHANDELIER, BOAT, 0x9D)

    def states(log):
        rows = {}
        for row in re.findall(r"Test thing (\d+) (-?\d+) (-?\d+) (-?\d+) (-?\d+) frame (\d+) state (\d+) "
                              r"at (-?\d+) (-?\d+) (-?\d+)", log):
            row = tuple(map(int, row))
            # Where a Skulltula or a token ends up differs by a few units, its number does not.
            key = row[:2] if row[0] in (SPIDER, TOKEN, SIRLOIN) else row[:5]
            rows.setdefault(key, {}).setdefault(row[5], []).append((row[6], row[7:]))
        return rows

    def play(number):
        name, scene, room, pos, first_mode, second_mode, changes = THINGS[number]
        port = args.server_port + 200 + number * 2
        _, proxy = run_case(quick, args.repo, name, None, 75, port, port + 1, scene << 9, pos,
                            {"DebugEnvironmentTest": first_mode}, {"DebugEnvironmentTest": second_mode}, room=room,
                            ready=lambda a, b: done in a and done in b)
        logs = proxy.alpha_text, proxy.beta_text
        if args.keep:
            for who, log in zip(("first", "second"), logs):
                with open(os.path.join(tempfile.gettempdir(), "mmo_things_%d_%s.log" % (number, who)), "w") as file:
                    file.write(log)
        if any(done not in log for log in logs):
            yield False, name + ": the test ran to its end for both players"
            return
        first, second = map(states, logs)
        changed, wrong, far = {}, [], []
        for key in sorted(set(first) | set(second)):
            sides = first.get(key, {}), second.get(key, {})
            samples = [[sorted(state for state, _ in side.get(frame, [])) for frame in frames] for side in sides]
            if any(sample != samples[0][0] for sample in samples[0]) and samples[0][-1] == samples[1][-1]:
                changed[key[0]] = changed.get(key[0], 0) + 1
            if key[0] in changes or key[0] in moving:
                if sum(a != b for a, b in zip(*samples)) > max_differences.get(key[0], 2) or samples[0][-1] != samples[1][-1]:
                    wrong.append((key, samples))
            if key[0] in moving:
                # It goes 5 to 15 units in a frame, and what comes from the room master is
                # some frames old. The start and a hit take a moment more.
                gaps = [math.dist(sides[0][frame][0][1], sides[1][frame][0][1])
                        for frame in frames if all(side.get(frame, [(0,)])[0][0] for side in sides)]
                if len(gaps) > 4 and sorted(gaps)[-4] > 90:
                    far.append((key, [int(gap) for gap in gaps]))
        for key, samples in wrong:
            print("  different for the two: %s %s" % (key, samples))
        yield not wrong, name + ": everything looks the same for both players"
        for actor, count in changes.items():
            if actor == BOAT:
                continue  # The path and number of boats are checked below.
            if actor == 0x9D:
                # Wanderers can walk into earshot as well as the chick we stood next to.
                yield changed.get(actor, 0) >= 1, name + ": a guest's march recruits chicks on both screens"
                continue
            yield changed.get(actor, 0) == count, "%s: %d of %d actors 0x%X changed for both" % (
                name, changed.get(actor, 0), count, actor)
        if first_mode >= 15 and second_mode >= 15:
            rows = [{int(frame): (held == "true", int(health), (int(x), int(z)), anim,
                                  int(hour) * 3600 + int(minute) * 60 + float(second))
                     for hour, minute, second, frame, held, health, x, z, anim in
                     re.findall(r"\[(\d+):(\d+):([\d.]+)\].*Test Gibdo grab frame (\d+) held (\w+) HP (\d+) at (-?\d+) (-?\d+) anim (\d+)", log)}
                    for log in logs]
            held, watched = rows if first_mode in (16, 18) else rows[::-1]
            grab = [frame for frame in held if held[frame][0]]
            if 16 in (first_mode, second_mode):
                yield len(grab) > 8 and held[grab[-1]][1] < held[60][1], (
                    "%s: the Gibdo holds and hurts one player %s" % (name, grab[:1] + grab[-1:]))
            else:
                way = max((math.dist(row[2], held[60][2]) for row in held.values()), default=0) if 60 in held else 0
                yield way > 30, "%s: the Gibdo walks to one player (%d)" % (name, way)
            if 20 in (first_mode, second_mode):
                # A Gibdo of the well waits a second after a player who gets free alone.
                free = next((frame for frame in sorted(held) if frame > 140 and not held[frame][0]), None)
                again = next((frame for frame in grab if free and frame > free), None)
                pause = held[again][4] - held[free][4] if again else 99
                yield free and free < 200 and pause > 2, (
                    "%s: the hit frees the player and leaves time to run (free %s, held again %s, %.1f s)" % (
                        name, free, again, pause))
            if 19 in (first_mode, second_mode):
                health = [[int(row) for row in re.findall(r"Test Gibdo grab frame .* health (\d+)", log)] for log in logs]
                yield all(row and row[0] - row[-1] == 1 for row in health), (
                    "%s: one hit of the watcher counts once for both %s" % (name, [row[:1] + row[-1:] for row in health]))
            # After the hold, or a hit, it can turn to the other player.
            last = grab[-1] + 30 if 16 in (first_mode, second_mode) and grab else 300
            last = 150 if 19 in (first_mode, second_mode) else last
            seen = [row for frame, row in watched.items() if frame < last]
            yield seen and not any(row[0] for row in seen) and len({row[1] for row in seen}) == 1, (
                "%s: the other player is not held or hurt %s" % (name, sorted({row[1] for row in seen})))
            # The two games do not count the frames from the same moment, so this goes by the clock.
            shown = [frame for frame in watched if 80 <= frame <= 300]
            same = [frame for frame in shown if any(
                math.dist(watched[frame][2], held[other][2]) < 8 and watched[frame][3] == held[other][3]
                for other in held if abs(watched[frame][4] - held[other][4]) < 0.5)]
            yield shown and len(same) >= 0.9 * len(shown), (
                "%s: both see the same place and animation (%d of %d)" % (name, len(same), len(shown)))
            return
        if 0x1DA in changes:
            yield all("Test Gibdo frame 280 switch true frozen false" in log for log in logs), (
                name + ": door open and both players released without leaving the room")
            for who, log, other, mode in (("host", logs[0], logs[1], first_mode), ("guest", logs[1], logs[0], second_mode)):
                stuck = re.findall(r"Test Gibdo frame (\d+) switch \w+ frozen true cs -1 ", log)
                # After the walk into the room. The end of the door scene can show in one sample.
                stuck = [int(frame) for frame in stuck if int(frame) >= 60]
                stuck = [frame for frame in stuck if frame + 5 in stuck]
                # The door shows itself to everyone when it opens (a cutscene of the scene).
                if mode == 4:
                    yield not stuck, "%s: the watching %s is never frozen outside the door scene %s" % (name, who, stuck)
                    yield "Showing the conversation" in log, "%s: the watching %s sees the conversation" % (name, who)
                else:
                    yield "text 0x138a" in log or stuck, "%s: the %s talked to the Gibdo" % (name, who)
        if 0x18F in changes:
            heights = [re.findall(r"Test pillar height ([-.0-9]+)", log) for log in logs]
            yield all(len(h) >= 7 and float(h[0]) == -2400 and float(h[-1]) == -600 for h in heights), (
                name + ": the pillar rises on both games " + str(heights))
        if BOAT in changes:
            for player, side in (("host", first), ("guest", second)):
                courses = [row for key, row in side.items() if key[0] == BOAT]
                travelled = [20 in row and 300 in row and math.dist(row[20][0][1], row[300][0][1]) > 100
                             for row in courses]
                yield len(courses) == 4 and all(travelled), name + ": all four boats travel the course for the " + player
        if any(key[0] in moving for key in first):
            for key, gaps in far:
                print("  far from each other: %s %s" % (key, gaps))
            yield not far, name + ": what moves is at the same place for both players"
        if TOKEN in changes:
            counts = [int(re.findall(r"Test tokens frame 300 count (\d+)", log)[0]) for log in logs]
            begin = [int(re.findall(r"Test tokens frame 20 count (\d+)", log)[0]) for log in logs]
            before, after = ([sum(len(side.get(frame, [])) for key, side in rows.items() if key[0] == TOKEN)
                              for rows in (first, second)] for frame in (160, 300))
            taken = before[0] - after[0]
            yield before[0] == before[1] == changes[TOKEN], name + ": each player sees the tokens %s" % before
            yield (counts[0] - begin[0] == counts[1] - begin[1] == taken > 0,
                   "%s: %d tokens taken, and they count once for each player: %s" % (name, taken, counts))

    quick = argparse.Namespace(**{**vars(args), "start_delay": 2, "keep": False})
    chosen = [i for i, row in enumerate(THINGS) if not args.scene or args.scene.lower() in row[0].lower()]
    # Five at a time: each one is two games.
    with ThreadPoolExecutor(5) as pool:
        for results in pool.map(lambda number: list(play(number)), chosen):
            yield from results


DAWNS = (
    ("South Clock Town", 0x6C, (-100., 0., -100.), {0xE2: "dog"}),
    ("Ikana Canyon", 0x10, (-100., 520., 1700.), {0xF1: "Guay", 0x8: "Octorok"}),
    ("Woodfall", 0x43, (1000., 170., 500.), {}),
    ("Termina Field", 0x2A, (0., 0., 2500.), {}),
)


def run_dawns(args):
    """Dawn places the actors of a scene again, but later for the second player. No enemy may be there twice."""
    done = "Test frame 300"

    def counts(log, frame):
        rows = re.findall(r"Test enemy (\d+) (\d+) frame %d count (\d+)" % frame, log)
        return {(int(actor), int(index)): int(count) for actor, index, count in rows}

    def play(number):
        name, scene, pos, named = DAWNS[number]
        port = args.server_port + 300 + number * 2
        _, proxy = run_case(quick, args.repo, name, None, 75, port, port + 1, scene << 9, pos,
                            {"DebugEnvironmentTest": 7}, {"DebugEnvironmentTest": 6},
                            ready=lambda a, b: done in a and done in b)
        logs = proxy.alpha_text, proxy.beta_text
        if any(done not in log for log in logs):
            yield False, name + ": the test ran to its end for both players"
            return
        master, guest = (counts(log, 300) for log in logs)
        copies = counts(logs[1], 180)
        yield bool(copies), "%s: the second player had %d enemies from the room master before its dawn" % (
            name, len(copies))
        for actor, what in named.items():
            found = [count for key, count in guest.items() if key[0] == actor]
            yield found and set(found) == {1}, "%s: each %s is there once: %s" % (name, what, found)
        double = {key: count for key, count in guest.items() if count > max(1, master.get(key, 0))}
        yield not double, "%s: no enemy is there twice %s" % (name, double or "")

    quick = argparse.Namespace(**{**vars(args), "start_delay": 2, "keep": False})
    chosen = [i for i, row in enumerate(DAWNS) if not args.scene or args.scene.lower() in row[0].lower()]
    with ThreadPoolExecutor(4) as pool:
        for results in pool.map(lambda number: list(play(number)), chosen):
            yield from results


def parse_pos(text):
    parts = text.split(",")
    if len(parts) != 3:
        raise argparse.ArgumentTypeError("use x,y,z")
    return tuple(float(part) for part in parts)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    here = os.path.dirname(os.path.abspath(__file__))
    repo = os.path.abspath(os.path.join(here, "..", ".."))
    parser.add_argument("--repo", default=repo)
    parser.add_argument("--game", default=None, help="game binary (default: <repo>/build/mm/2s2h.elf)")
    parser.add_argument("--server", default=None, help="server binary (default: <repo>/server/build/MMOnlineServer)")
    parser.add_argument("--template", default=None, help="config to copy (default: <repo>/2ship2harkinian.json)")
    parser.add_argument("--server-port", type=int, default=21071)
    parser.add_argument("--proxy-port", type=int, default=21072)
    parser.add_argument("--start-delay", type=int, default=14, help="seconds before the second client starts")
    parser.add_argument("--stable-wait", type=int, default=70, help="seconds to watch the stable match")
    parser.add_argument("--clock-wait", type=int, default=55, help="seconds to watch the server clock (3 phases of 15 s)")
    parser.add_argument("--enemy-wait", type=int, default=75, help="seconds to watch the enemy sync")
    parser.add_argument("--death-wait", type=int, default=55, help="seconds to watch the enemy death")
    parser.add_argument("--spawn-wait", type=int, default=45, help="seconds to watch the enemy spawn")
    parser.add_argument("--entrance", type=int, default=None, help="entrance id for the enemy case (default: Termina Field)")
    parser.add_argument(
        "--pos",
        type=parse_pos,
        default=None,
        help="warp position x,y,z for the enemy case (default: next to the Deku Babas)",
    )
    parser.add_argument("--keep", action="store_true", help="copy the client logs to the temp folder")
    parser.add_argument("--headless", action="store_true",
                        help="draw the games on invisible screens (needs cage)")
    parser.add_argument("--scene", help="only the scenes with this text in their name, for obstacles, things, dawns, ride (won, lost, frozen, mask or late) and ranch (aliens, clock, late, effects, zora, form, distance, timeout, practice or sword)")
    parser.add_argument("--display", default=os.environ.get("DISPLAY", ":0"))
    parser.add_argument("--wayland-display", default=os.environ.get("WAYLAND_DISPLAY", "wayland-0"))
    parser.add_argument(
        "--case",
        choices=("all", "stable", "clock", "enemy", "death", "world", "songs", "spawn", "kill", "owner", "grass", "environment", "hearts",
                 "takeover", "progress", "chat", "lobby", "soaring", "temple", "ranch", "ride", "kafei", "leaving", "robbery", "texts", "scenes", "busy", "cycle", "obstacles", "things", "dawns"),
        default="all",
    )
    args = parser.parse_args()

    args.repo = os.path.abspath(args.repo)
    args.game = args.game or os.path.join(args.repo, "build", "mm", "2s2h.elf")
    args.server = args.server or os.path.join(args.repo, "server", "build", "MMOnlineServer")
    args.template = args.template or os.path.join(args.repo, "2ship2harkinian.json")

    for path in (args.game, args.server, args.template):
        if not os.path.exists(path):
            raise SystemExit("missing file: %s" % path)

    passed = True

    if args.case in ("all", "stable"):
        text, proxy = run_stable(args, args.repo)
        for ok, message in check_stable_match(parse_sync_lines(text), proxy.notes):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "clock"):
        text, proxy = run_clock(args, args.repo)
        for ok, message in check_server_clock(parse_sync_lines(text), proxy.notes, proxy.world_times):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "enemy"):
        text, proxy = run_enemy(args, args.repo)
        for ok, message in check_enemy_sync(parse_enemy_lines(text), proxy.notes):
            if ok is None:
                print("  SKIP %s" % message)
                continue
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "death"):
        text, proxy = run_death(args, args.repo)
        for ok, message in check_enemy_death(proxy.deaths, parse_death_lines(text), parse_enemy_lines(text), proxy.notes):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "world"):
        for ok, message in run_world(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "songs"):
        for ok, message in run_songs(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "spawn"):
        text, proxy = run_spawn(args, args.repo)
        for ok, message in check_enemy_spawn(proxy.rewrite, parse_spawn_lines(text), proxy.spawns, proxy.notes):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "kill"):
        text, proxy = run_kill(args, args.repo)
        for ok, message in check_follower_kill(proxy.death_senders, proxy.alpha_text):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "owner"):
        text, proxy = run_owner(args, args.repo)
        for ok, message in check_room_owner(proxy.alpha_text, proxy.beta_text):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "takeover") and os.name != "nt":
        for ok, message in run_takeover(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "progress") and os.name != "nt":
        for ok, message in run_progress(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "chat") and os.name != "nt":
        for ok, message in run_chat(args):
            print("  %s %s" % ("SKIP" if ok is None else "PASS" if ok else "FAIL", message))
            passed = passed and ok is not False

    if args.case in ("all", "lobby") and os.name != "nt":
        for ok, message in run_lobby(args):
            print("  %s %s" % ("SKIP" if ok is None else "PASS" if ok else "FAIL", message))
            passed = passed and ok is not False

    if args.case in ("all", "temple"):
        for ok, message in run_temple(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "soaring") and os.name != "nt":
        for ok, message in run_soaring(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "hearts"):
        for ok, message in run_hearts(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "environment"):
        for ok, message in run_environment(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "obstacles"):
        for ok, message in run_obstacles(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "dawns"):
        for ok, message in run_dawns(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "ranch"):
        for ok, message in run_ranch(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "ride"):
        for ok, message in run_ride(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "kafei") and os.name != "nt":
        for ok, message in run_kafei(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "leaving") and os.name != "nt":
        for ok, message in run_leaving(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "robbery") and os.name != "nt":
        for ok, message in run_robbery(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "texts") and os.name != "nt":
        for ok, message in run_texts(args):
            print("  %s a shared text: %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "scenes") and os.name != "nt":
        for ok, message in scene_drift.run_scenes(args, sys.modules[__name__]):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "busy") and os.name != "nt":
        for ok, message in run_busy(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "cycle") and os.name != "nt":
        for ok, message in run_cycle(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "things"):
        for ok, message in run_things(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    if args.case in ("all", "grass"):
        for ok, message in run_grass(args):
            print("  %s %s" % ("PASS" if ok else "FAIL", message))
            passed = passed and ok

    print("\n%s" % ("all checks passed" if passed else "some checks failed"))
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())

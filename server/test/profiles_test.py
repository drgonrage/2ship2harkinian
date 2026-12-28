"""Isolated loopback tests. Needs an OpenSSL-enabled build and the openssl command."""
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import signal
import socket
import ssl
import struct
import subprocess
import tempfile
import time
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from server_relay_test import ServerCase
from mmo_proxy_test import PROTOCOL_VERSION, WorldClient, new_inflater, prepare_home, read_game_log, signal_game, start_game

PASSWORD = "example password for loopback only"
SAVE = dict(slot=0, name=[23, 37, 41, 43, 62, 62, 62, 62], health=42, magic=0,
            cycle=1, rupees=33, ammo=[0, 0, 0, 0, 0])


def inventory(bottle):
    items = [255] * 48
    items[18] = bottle
    return dict(items=items, counts=[0] * 24, equipment=0x21, upgrades=0x120000,
                slots=[18, 255, 255], buttons=[bottle, 255, 255])


def own(scenes=0):
    """The flags and counts of a player. scenes: how many scenes have flags."""
    return dict(bank=4999, hearts=0x80, quest=0x30000040, maps=[7] * 10, keys=[-1, 2] + [0] * 7, fairies=[15] * 10,
                tokens=[30, 4], stolen=[0x12, 0x10], song=[5, 0, 18, 0, 80, 0, 0, 0] * 16, dpadItems=[255] * 4,
                dpadSlots=[255] * 4, events=[255] * 100,
                scenes={str(scene): [0xFFFFFFFF] * 5 for scene in range(scenes)})


class Profiles(ServerCase):
    security = ()

    def start_server(self):
        self.cert = self.state.with_suffix(".crt")
        key = self.state.with_suffix(".key")
        if not key.exists():
            subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                            "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
                            "-keyout", key, "-out", self.cert], check=True, stderr=subprocess.DEVNULL)
        env = dict(MMO_TLS_CERT=str(self.cert), MMO_TLS_KEY=str(key))
        with patch.dict(os.environ, env):
            super().start_server()

    def open_socket(self):
        context = ssl.create_default_context(cafile=self.cert)
        raw = socket.create_connection(("127.0.0.1", self.port), timeout=5)
        return context.wrap_socket(raw, server_hostname="localhost")

    def connect(self, name="Alpha", session="", room="default"):
        sock = self.open_socket()
        self.addCleanup(sock.close)
        c = WorldClient.__new__(WorldClient)
        c.sock, c.inflater = sock, new_inflater()
        c.send(dict(type="HANDSHAKE", state=dict(name=name, version=PROTOCOL_VERSION), session=session, room=room))
        c.room_info = c.expect("ROOM_INFO")
        self.assertTrue(c.room_info["profiles"])
        return c

    def sign_in(self, create=False, password=PASSWORD, **kwargs):
        c = self.connect(**kwargs)
        self.assertIn("/login", c.expect("CHAT")["text"])
        time.sleep(0.55)
        c.send({"type": "PROFILE_AUTH", "password": password, "register": create})
        return c

    def test_distinct_inventories(self):
        for name, bottle in [("Alpha", 0x13), ("Beta", 0x14)]:
            player = self.sign_in(True, name=name)
            self.assertIsNone(player.expect("PROFILE")["save"])
            save = dict(SAVE, inventory=inventory(bottle))
            for invalid in [dict(inventory(bottle), slots=[48, 0, 0]), dict(inventory(bottle), upgrades=4)]:
                player.send(dict(type="PROFILE_SAVE", save=dict(SAVE, inventory=invalid)))
                self.assertIsNone(player.expect("PROFILE_SAVED", 0.3))
            player.send(dict(type="PROFILE_SAVE", save=save))
            self.assertEqual(player.expect("PROFILE_SAVED")["save"], save)
            player.sock.close()
        for name, bottle in [("Beta", 0x14), ("Alpha", 0x13)]:
            player = self.sign_in(name=name)
            self.assertEqual(player.expect("PROFILE")["save"]["inventory"], inventory(bottle))

    def test_own_flags_and_counts(self):
        player = self.sign_in(True)
        self.assertIsNone(player.expect("PROFILE")["save"])
        player.clock(1)
        good = own()
        for wrong in (dict(bank=10000), dict(bank=-1), dict(bank=1.5), dict(hearts=0x81), dict(hearts=0x150),
                      dict(quest=1 << 32), dict(keys=[100] + [0] * 8), dict(keys=[0] * 8), dict(maps=[8] * 10),
                      dict(tokens=[1]), dict(stolen=[0, 0x50]), dict(song=[0] * 127), dict(song=[256] * 128),
                      dict(song={}), dict(events=[0] * 99), dict(events="x"), dict(dpadItems=[0] * 5),
                      dict(scenes=[]), dict(scenes={"-1": [0] * 5}), dict(scenes={"1": [0] * 4}),
                      dict(scenes={"1000": [0] * 5}), dict(scenes={"1": [-1] * 5}), dict(rewards=5),
                      dict(rewards=[1] * 65), dict(rewards=[-1]), dict(rewards=[0x6400]), dict(more=1)):
            # The server drops a save that comes within half a second of the last one.
            player.send(dict(type="PROFILE_SAVE", save=dict(SAVE, inventory=inventory(0x13), own=dict(good, **wrong))))
            self.assertIsNone(player.expect("PROFILE_SAVED", 0.55), wrong)
        # It does not go without the inventory either.
        player.send(dict(type="PROFILE_SAVE", save=dict(SAVE, own=good)))
        self.assertIsNone(player.expect("PROFILE_SAVED", 1))
        # The biggest one, and a save from an older game before it.
        for save in (dict(SAVE, inventory=inventory(0x13)),
                     dict(SAVE, inventory=inventory(0x13), own=own(113)),
                     dict(SAVE, inventory=inventory(0x13), own=dict(own(113), song=[], rewards=[0x3908, 0x1780]))):
            player.send(dict(type="PROFILE_SAVE", save=save))
            self.assertEqual(player.expect("PROFILE_SAVED")["save"], save)
            time.sleep(0.55)
        player.close()
        self.stop_server()
        self.start_server()
        player = self.sign_in()
        profile = player.expect("PROFILE")
        self.assertEqual((profile["save"], profile["missedCycle"]), (save, False))

    def test_song_then_moon(self):
        players = []
        for name, equipment in [("Alpha", 0x21), ("Beta", 0x13)]:
            c = self.sign_in(True, name=name)
            self.assertIsNone(c.expect("PROFILE")["save"])
            c.clock(1)
            save = dict(SAVE, inventory=dict(inventory(0x13), equipment=equipment), own=own(3))
            c.send(dict(type="PROFILE_SAVE", save=save))
            self.assertEqual(c.expect("PROFILE_SAVED")["save"], save)
            players.append(c)
        players[0].send(dict(type="SOT_REQUEST"))
        self.assertTrue(players[1].expect("SOT_PROMPT"))
        for c in players:
            c.send(dict(type="SOT_VOTE", agree=True))
        for c in players:
            self.assertTrue(c.expect("SOT_RESET"))
            c.close()
        for cycle in [2, 3]:
            for name, equipment in [("Alpha", 0x21), ("Beta", 0x13)]:
                c = self.sign_in(name=name)
                profile = c.expect("PROFILE")
                save = profile["save"]
                self.assertEqual((save["cycle"], save["rupees"]), (cycle, 0))
                # The game resets these, so the server tells it to.
                self.assertEqual((profile["missedCycle"], save["own"]), (True, own(3)))
                self.assertEqual(save["inventory"]["equipment"], equipment)
                self.assertEqual(save["inventory"]["items"][18], 0x12)
                self.assertEqual(save["inventory"]["buttons"][0], 0x12)
                if cycle == 2:
                    # A new potion and a different sword should be lost in the crash.
                    changed = dict(save, inventory=dict(inventory(0x14), equipment=0x12), own=own(5))
                    c.send(dict(type="PROFILE_SAVE", save=changed))
                    self.assertEqual(c.expect("PROFILE_SAVED")["save"], changed)
                    c.close()
                    c = self.sign_in(name=name)
                    self.assertFalse(c.expect("PROFILE")["missedCycle"])
                c.close()
            if cycle == 2:
                self.stop_server()
                state = json.loads(self.state.read_text())
                state["rooms"]["default"].update(visited=True, day=4, time=0x4000)
                self.state.write_text(json.dumps(state))
                self.start_server()

    def test_tls_only(self):
        with socket.create_connection(("127.0.0.1", self.port), timeout=3) as sock:
            sock.sendall(struct.pack("<I", 2) + b"{}")
            self.assertIn(b"It needs TLS", sock.recv(1000))
            sock.settimeout(5)
            try:
                self.assertFalse(sock.recv(10))  # nothing else, and the server closes it
            except ConnectionResetError:
                pass
        context = ssl.create_default_context(cafile=self.cert)
        with socket.create_connection(("127.0.0.1", self.port), timeout=3) as sock:
            with self.assertRaises(ssl.SSLCertVerificationError):
                context.wrap_socket(sock, server_hostname="wrong.invalid")
        self.connect()

    def test_account_scope_and_reconnect(self):
        c = self.sign_in(True)
        self.assertIsNone(c.expect("PROFILE")["save"])
        guest = self.connect("Beta")
        guest.send(dict(type="PROFILE_SAVE", save=SAVE))
        self.assertIsNone(guest.expect("PROFILE_SAVED", 0.25))
        for invalid in [dict(SAVE, health=9999), dict(SAVE, slot=-1), dict(SAVE, cycle=2), dict(SAVE, flags={})]:
            c.send(dict(type="PROFILE_SAVE", save=invalid))
            self.assertIsNone(c.expect("PROFILE_SAVED", 0.55))
        c.send(dict(type="PROFILE_SAVE", save=SAVE))
        self.assertEqual(c.expect("PROFILE_SAVED")["save"], SAVE)
        self.assertIsNone(guest.expect("PROFILE", 0.2))
        duplicate = self.sign_in()
        self.assertIn("in use", duplicate.expect("CHAT")["text"])
        c.sock.close()
        time.sleep(0.15)
        resumed = self.connect(session=c.room_info["session"])
        recovered = resumed.expect("PROFILE")
        self.assertTrue(recovered["resumed"])
        self.assertEqual(recovered["save"], SAVE)
        self.assertIn("failed", self.sign_in(password=PASSWORD + "x").expect("CHAT")["text"])
        self.assertIn("failed", self.sign_in(room="another").expect("CHAT")["text"])
        for file in self.state.parent.rglob("*"):
            if file.is_file():
                self.assertNotIn(PASSWORD.encode(), file.read_bytes())

    @unittest.skipUnless(os.environ.get("MMO_TEST_SLOT"), "set MMO_TEST_SLOT to a normal room slot for a hidden game")
    @unittest.skipUnless("MMO_TEST_SLOT" in os.environ, "set MMO_TEST_SLOT to a room save")
    def test_game_login(self):
        self.game_login(Path(os.environ["MMO_TEST_SLOT"]))

    def test_new_machine(self):
        self.game_login(None)

    def game_login(self, source, host="tls://localhost", env=None):
        from virtual_keyboard import VirtualKeyboard

        repo = Path(__file__).resolve().parents[2]
        root = self.state.parent
        home = root / "game"
        original = source.read_bytes() if source else None
        c = self.sign_in(True)
        self.assertIsNone(c.expect("PROFILE")["save"])
        # A balance above the wallet capacity has to be clamped by the game and saved back.
        if source:
            data = json.loads(original)["newCycleSave"]["save"]["saveInfo"]["playerData"]
            save = dict(SAVE, name=data["playerName"], rupees=9999)
        else:
            save = dict(SAVE, inventory=inventory(0x13), rupees=9999)
        c.send(dict(type="PROFILE_SAVE", save=save))
        self.assertEqual(c.expect("PROFILE_SAVED")["save"], save)
        folder = home / "saves" / "online" / c.room_info["saveId"]
        folder.mkdir(parents=True)
        for filename in ("file1.json", "file1backup.json"):
            if source:
                shutil.copy(source, folder / filename)
        c.sock.close()
        prepare_home(repo, repo / "2ship2harkinian.json", home, "Alpha", self.port,
                     extra_cvars={"Host": host, "FlagSync": 1, "QuestSync": 1, "Chat": 1, "DebugQuestTest": 1})
        config = home / "2ship2harkinian.json"
        settings = json.loads(config.read_text())
        settings["WarpPoints"] = {}
        settings["CVars"]["gEnhancements"]["Cutscenes"]["SkipToFileSelect"] = 1
        config.write_text(json.dumps(settings))
        args = SimpleNamespace(game=os.environ.get("MMO_TEST_GAME", str(repo / "build/mm/2s2h.elf")), headless=True)
        with (root / "game.log").open("w") as log:
            game = start_game(args, str(home), dict(os.environ, **(dict(MMO_TLS_CA=str(self.cert)) if env is None else env)),
                              log, 0)
        try:
            deadline = time.monotonic() + 50
            while "save slots " + c.room_info["saveId"] not in read_game_log(home):
                self.assertIsNone(game.poll())
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.2)
            time.sleep(3)
            kb = VirtualKeyboard(str(root / "wl-0"))
            try:
                time.sleep(0.8)
                kb.tap("/")
                time.sleep(0.5)
                kb.type("login")
                kb.tap("enter")
                time.sleep(0.6)
                self.assertEqual(read_game_log(home).count("Chat: open"), 2)
                kb.type(PASSWORD)
                kb.tap("enter")
            finally:
                kb.close()
            path, = Path(str(self.state) + ".players").glob("*.json")
            deadline = time.monotonic() + 60
            while time.monotonic() < deadline:
                restored = json.loads(path.read_text())["save"]
                if restored["rupees"] < 9999:
                    break
                # The game sends no save during the talk of the first visit, so read it.
                with (home / "mmonline_test_commands.txt").open("a") as commands:
                    commands.write("press 0x8000 2\n")
                time.sleep(0.5)
            self.assertGreater(restored["rupees"], 0)
            self.assertLess(restored["rupees"], 9999)
            self.assertNotIn(PASSWORD, read_game_log(home) + self.log.read_text())
            if source:
                self.assertEqual(source.read_bytes(), original)
            else:
                self.assertTrue((folder / "file1.json").exists())
                self.assertIn("Restored linked inventory", read_game_log(home))
                self.assertEqual(restored["inventory"]["items"][18], 0x13)
                self.assertEqual(restored["inventory"]["slots"][0], 18)
                self.assertEqual(restored["inventory"]["buttons"][0], 0x13)
                self.assertEqual(restored["inventory"]["equipment"], 0x21)
        finally:
            if game.poll() is None:
                signal_game(game, signal.SIGTERM)
                try:
                    game.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    signal_game(game, signal.SIGKILL)
                    game.wait(timeout=5)

    def test_restart_and_backup(self):
        c = self.sign_in(True)
        self.assertIsNone(c.expect("PROFILE")["save"])
        c.send(dict(type="PROFILE_SAVE", save=SAVE))
        self.assertEqual(c.expect("PROFILE_SAVED")["save"], SAVE)
        self.stop_server()
        before = json.loads(self.state.read_text())
        path, = Path(str(self.state) + ".players").glob("*.json")
        path.with_suffix(".json.tmp").write_text("{")
        self.start_server()
        c = self.sign_in()
        self.assertEqual(c.expect("PROFILE")["save"], SAVE)
        c.send(dict(type="PROFILE_SAVE", save=dict(SAVE, rupees=10)))
        self.assertEqual(c.expect("PROFILE_SAVED")["save"]["rupees"], 10)
        self.stop_server()
        self.assertEqual(json.loads(self.state.read_text()), before)
        path.write_text("{")
        self.start_server()
        c = self.sign_in()
        self.assertEqual(c.expect("PROFILE")["save"], SAVE)
        c.sock.close()
        path.with_suffix(".json.bak").write_text("{")
        self.assertIn("failed", self.sign_in(True).expect("CHAT")["text"])
        self.assertEqual(path.read_text(), "{")


class OwnCertificate(Profiles):
    """The server without any option: it makes its certificate, and has accounts."""

    def start_server(self):
        ServerCase.start_server(self)
        self.cert = Path(str(self.state) + ".tls-key.pem")
        self.address = re.search(r"tls://localhost#[0-9a-f]{64}\n", self.log.read_text()).group().strip()

    def test_certificate(self):
        if os.name != "nt":
            self.assertEqual(self.cert.stat().st_mode & 0o777, 0o600)
        with ssl.create_default_context(cafile=self.cert).wrap_socket(
                socket.create_connection(("127.0.0.1", self.port)), server_hostname="localhost") as sock:
            self.assertEqual(hashlib.sha256(sock.getpeercert(True)).hexdigest(), self.address.split("#")[1])
        content, address = self.cert.read_bytes(), self.address
        self.stop_server()
        self.start_server()
        self.assertEqual((self.cert.read_bytes(), self.address), (content, address))
        # A damaged file stops the server, and is not replaced.
        self.stop_server()
        self.cert.write_text("damaged")
        result = run_server("--port", str(self.port), "--state", self.state)
        self.assertEqual(result.returncode, 1)
        self.assertIn("could not use the certificate", result.stdout)
        self.assertEqual(self.cert.read_text(), "damaged")
        self.cert.write_bytes(content)
        self.start_server()

    def test_address_in_the_game(self):
        """The network code of the game, without the game."""
        repo = Path(__file__).resolve().parents[2]
        network = repo / "mm/2s2h/Network"
        with tempfile.TemporaryDirectory() as folder:
            program = Path(folder, "client")
            subprocess.run(["c++", "-std=c++20", "-pthread", "-DMMO_OPENSSL", f"-I{repo / 'server/src'}", f"-I{network}",
                            repo / "server/test/tls_address_test.cpp",
                            *(network / f"{name}.cpp" for name in ("Network", "FrameCodec", "sox")),
                            "-lz", "-lssl", "-lcrypto", "-o", program], check=True)

            def connect(address, **env):
                return subprocess.run([program, address, str(self.port)], env=dict(os.environ, **env), text=True,
                                      capture_output=True, timeout=20).stdout.strip()

            name, mark = self.address.split("#")
            wrong = ("0" if mark[0] != "0" else "1") + mark[1:]
            self.assertEqual(connect(self.address), "connected")
            self.assertEqual(connect(f"tls://127.0.0.1#{mark.upper()}"), "connected")
            self.assertIn("another certificate", connect(f"{name}#{wrong}"))
            # The certificate alone is no reason to trust it.
            self.assertIn("whole address", connect(name))
            self.assertIn("not complete", connect(self.address[:-1]))
            self.assertIn("not complete", connect(name + "#"))
            # Also not when the usual check would accept it.
            self.assertIn("another certificate", connect(f"{name}#{wrong}", MMO_TLS_CA=str(self.cert)))
            self.assertEqual(connect(name, MMO_TLS_CA=str(self.cert)), "connected")
            self.assertIn("needs TLS", connect("127.0.0.1"))

    def test_new_machine(self):
        self.game_login(None, self.address, {})


class WithoutTls(Profiles):
    """tls=0 keeps the accounts."""
    security = ("tls=0",)

    def start_server(self):
        ServerCase.start_server(self)
        self.assertIn("TLS off, player saves on", self.log.read_text())
        self.assertFalse(Path(str(self.state) + ".tls-key.pem").exists())

    def open_socket(self):
        return socket.create_connection(("127.0.0.1", self.port), timeout=5)

    def test_tls_only(self):
        self.connect()

    def test_new_machine(self):
        self.game_login(None, "127.0.0.1", {})


class Switches(unittest.TestCase):
    def check(self, *options, env=None, expected):
        with tempfile.TemporaryDirectory() as folder, socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
            probe.close()
            state = Path(folder, "state.json")
            result = run_server(*options, "--port", str(port), "--state", state, env=env)
            self.assertIn(expected, result.stdout)
            self.assertEqual(Path(str(state) + ".players").exists(), "saves on" in result.stdout)

    def test_switches(self):
        self.check(expected="TLS on, player saves on")
        self.check("tls=1", "profiles=1", expected="TLS on, player saves on")
        self.check("profiles=0", expected="TLS on, player saves off")
        self.check("tls=0", expected="TLS off, player saves on")
        self.check("tls=0", "profiles=0", expected="TLS off, player saves off")
        self.check(env=dict(MMO_PROFILES="0"), expected="TLS on, player saves off")
        self.check("tls=off", expected="use 0 or 1 in 'tls=off'")


def run_server(*options, env=None):
    """Start the server, stop it when it listens, and return what it printed."""
    program = Path(__file__).resolve().parents[1] / "build" / ("MMOnlineServer.exe" if os.name == "nt" else "MMOnlineServer")
    server = subprocess.Popen([os.getenv("MMO_TEST_SERVER", program), *options], env=dict(os.environ, **(env or {})),
                              stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(0.7)
    server.terminate()
    output, _ = server.communicate(timeout=10)
    return subprocess.CompletedProcess(options, server.returncode, output)


if __name__ == "__main__":
    unittest.main(verbosity=2)

"""Isolated loopback tests. Needs an OpenSSL-enabled build and the openssl command."""
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import ssl
import struct
import subprocess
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


class Profiles(ServerCase):
    def start_server(self):
        self.cert = self.state.with_suffix(".crt")
        key = self.state.with_suffix(".key")
        if not key.exists():
            subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                            "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
                            "-keyout", key, "-out", self.cert], check=True, stderr=subprocess.DEVNULL)
        env = dict(MMO_TLS_CERT=str(self.cert), MMO_TLS_KEY=str(key), MMO_PROFILES="1")
        with patch.dict(os.environ, env):
            super().start_server()

    def connect(self, name="Alpha", session="", room="default"):
        context = ssl.create_default_context(cafile=self.cert)
        raw = socket.create_connection(("127.0.0.1", self.port), timeout=5)
        sock = context.wrap_socket(raw, server_hostname="localhost")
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

    def test_song_then_moon(self):
        players = []
        for name, equipment in [("Alpha", 0x21), ("Beta", 0x13)]:
            c = self.sign_in(True, name=name)
            self.assertIsNone(c.expect("PROFILE")["save"])
            c.clock(1)
            save = dict(SAVE, inventory=dict(inventory(0x13), equipment=equipment))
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
                save = c.expect("PROFILE")["save"]
                self.assertEqual((save["cycle"], save["rupees"]), (cycle, 0))
                self.assertEqual(save["inventory"]["equipment"], equipment)
                self.assertEqual(save["inventory"]["items"][18], 0x12)
                self.assertEqual(save["inventory"]["buttons"][0], 0x12)
                if cycle == 2:
                    # A new potion and a different sword should be lost in the crash.
                    changed = dict(save, inventory=dict(inventory(0x14), equipment=0x12))
                    c.send(dict(type="PROFILE_SAVE", save=changed))
                    self.assertEqual(c.expect("PROFILE_SAVED")["save"], changed)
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
            try:
                self.assertFalse(sock.recv(10))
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
    def test_game_login(self):
        self.game_login(Path(os.environ["MMO_TEST_SLOT"]))

    def test_new_machine(self):
        self.game_login(None)

    def game_login(self, source):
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
                     extra_cvars={"Host": "tls://localhost", "FlagSync": 1, "QuestSync": 1, "Chat": 1})
        config = home / "2ship2harkinian.json"
        settings = json.loads(config.read_text())
        settings["WarpPoints"] = {}
        settings["CVars"]["gEnhancements"]["Cutscenes"]["SkipToFileSelect"] = 1
        config.write_text(json.dumps(settings))
        args = SimpleNamespace(game=str(repo / "build/mm/2s2h.elf"), headless=True)
        with (root / "game.log").open("w") as log:
            game = start_game(args, str(home), dict(os.environ, MMO_TLS_CA=str(self.cert)), log, 0)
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
            for _ in range(100):
                restored = json.loads(path.read_text())["save"]
                if restored["rupees"] < 9999:
                    break
                time.sleep(0.2)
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


if __name__ == "__main__":
    unittest.main(verbosity=2)

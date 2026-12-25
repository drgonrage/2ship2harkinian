"""Loopback tests for MMOnlineServer. Run with python3 server/test/server_relay_test.py."""

import base64
import json
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import tempfile
import time
import unittest

from mmo_proxy_test import WorldClient, new_inflater, recv_frame


class ServerRelayTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.state = Path(temp.name) / "state.json"
        self.log = Path(temp.name) / "server.log"
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            self.port = probe.getsockname()[1]
        server = Path(__file__).resolve().parents[1] / "build" / "MMOnlineServer"
        if os.name == "nt":
            server = server.with_suffix(".exe")
        with self.log.open("wb") as log:
            self.server = subprocess.Popen(
                [os.getenv("MMO_TEST_SERVER", server), "--port", str(self.port), "--state", self.state],
                stdout=log, stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0,
            )
        self.expected_exit = 0
        self.addCleanup(self.stop_server)
        for _ in range(200):
            if self.state.exists():
                return
            if self.server.poll() is not None:
                break
            time.sleep(0.025)
        self.fail(self.log.read_text())

    def stop_server(self):
        if self.server.poll() is None:
            self.server.send_signal(signal.CTRL_BREAK_EVENT if os.name == "nt" else signal.SIGTERM)
        self.assertEqual(self.server.wait(timeout=10), self.expected_exit, self.log.read_text())

    def join(self, name, scene=10, **kwargs):
        client = WorldClient(self.port, name, scene, **kwargs)
        self.addCleanup(client.close)
        self.assertTrue(client.client_id)
        return client

    def test_destinations(self):
        sender = self.join("Alpha")
        nearby = self.join("Beta")
        next_room = self.join("Gamma", game_room=1)
        next_scene = self.join("Delta", scene=11)
        other = self.join("Epsilon", room="other")
        for viewer in (nearby, other):
            sender.send(dict(type="PLAYER_UPDATE", targetClientId=viewer.client_id, sceneNum=10, roomNum=0, index=-1))

        kinds = [("NPC_UPDATE", {}), ("ENEMY_UPDATE", {}), ("ENEMY_UPDATE", {"carried": True}),
                 ("ENEMY_HIT", {"prop": True}), ("ENEMY_HIT", {}), ("ENEMY_DEATH", {})]
        for index, (kind, flags) in enumerate(kinds):
            sender.send(dict(type=kind, sceneNum=10, roomNum=0, index=index, **flags))

        # Wait until the server has handled the whole batch. Each viewer's
        # reply will now follow every update routed to that connection.
        self.assertIn("cycle", sender.load_world())
        for viewer, expected in [(nearby, [-1, 0, 1, 2, 3, 4, 5]), (next_room, [0, 2, 3, 4, 5]),
                                 (next_scene, [3, 4, 5]), (other, [])]:
            viewer.send({"type": "WORLD_STATE_REQUEST"})
            received = []
            while True:
                packet = json.loads(recv_frame(viewer.sock, viewer.inflater))
                if packet["type"] == "WORLD_STATE":
                    break
                if "index" in packet:
                    self.assertEqual(packet["clientId"], sender.client_id)
                    received.append(packet["index"])
            self.assertEqual(received, expected, viewer.name)

        next_scene.state["sceneNum"] = 10
        next_scene.send(dict(type="UPDATE_CLIENT_STATE", state=next_scene.state))
        self.assertIn("cycle", next_scene.load_world())
        sender.send(dict(type="ENEMY_UPDATE", sceneNum=10, roomNum=0, index=6))
        self.assertEqual(next_scene.expect("ENEMY_UPDATE")["index"], 6)

    def test_death_during_scene_change(self):
        master = self.join("Alpha")
        viewer = self.join("Beta", scene=11)
        viewer.load_world()
        # The game can enter a scene before its next UPDATE_CLIENT_STATE.
        viewer.send_world(dict(type="WORLD_SCENE_ENTER", scene=10))
        self.assertIn("cycle", viewer.load_world())
        master.send(dict(type="ENEMY_DEATH", sceneNum=10, roomNum=0, id=347, homeX=-2925, homeZ=3364))
        self.assertEqual(viewer.expect("ENEMY_DEATH")["id"], 347)

    def test_reconnect(self):
        first = self.join("Alpha")
        active = self.join("Beta", requested_id=first.client_id)
        self.assertNotEqual(active.client_id, first.client_id)
        first.close()
        self.assertEqual(len(active.expect("ALL_CLIENT_STATE")["state"]), 1)
        again = self.join("Alpha", requested_id=first.client_id)
        self.assertEqual(again.client_id, first.client_id)
        self.assertEqual(again.room_info["saveId"], active.room_info["saveId"])
        self.assertIn("cycle", again.load_world())

    def state_of(self, viewer, client, wait=3.0):
        """The next slow state of this client that the viewer gets."""
        deadline = time.monotonic() + wait
        while time.monotonic() < deadline:
            packet = viewer.expect("UPDATE_CLIENT_STATE", deadline - time.monotonic())
            if packet and packet["clientId"] == client.client_id:
                return packet["state"]
        return None

    def test_silent_client(self):
        silent = self.join("Alpha")
        viewer = self.join("Beta")
        start = time.monotonic()
        state = None
        while state is None and time.monotonic() - start < 8:
            viewer.send(dict(type="HEARTBEAT"))
            state = self.state_of(viewer, silent, 0.5)
        self.assertIsNotNone(state)
        self.assertIs(state["online"], False)
        self.assertEqual(state["sceneNum"], 10)
        self.assertGreater(time.monotonic() - start, 3)
        self.assertLess(time.monotonic() - start, 6)

        # Somebody who joins now must not take the silent client for the room master.
        late = self.join("Gamma")
        late.send(dict(type="UPDATE_CLIENT_STATE", state=late.state))
        roster = {entry["clientId"]: entry["online"] for entry in viewer.expect("ALL_CLIENT_STATE")["state"]}
        self.assertEqual(roster, {silent.client_id: False, viewer.client_id: True, late.client_id: True})

        # The backlog comes first, then the client is back. It is told that it was away.
        silent.send(dict(type="ENEMY_UPDATE", sceneNum=10, roomNum=0, index=1))
        self.assertEqual(viewer.expect("ENEMY_UPDATE")["index"], 1)
        self.assertIs(self.state_of(viewer, silent)["online"], True)
        self.assertIs(self.state_of(silent, silent)["online"], False)
        self.assertIs(self.state_of(silent, silent)["online"], True)

    def test_silent_client_leaves_at_once(self):
        silent = self.join("Alpha")
        viewer = self.join("Beta")
        for _ in range(12):
            viewer.send(dict(type="HEARTBEAT"))
            time.sleep(0.4)
        self.assertIs(self.state_of(viewer, silent)["online"], False)
        # It sends once more and closes before it would count as back.
        silent.send(dict(type="HEARTBEAT"))
        time.sleep(0.1)
        silent.close()
        self.assertEqual(len(viewer.expect("ALL_CLIENT_STATE")["state"]), 1)
        self.assertIsNone(self.state_of(viewer, silent, 1.0))

    def test_session_takes_the_id_back(self):
        ghost = self.join("Alpha")
        viewer = self.join("Beta")
        key = ghost.room_info["session"]
        self.assertEqual(len(key), 32)
        self.assertNotEqual(key, viewer.room_info["session"])

        for wrong in ("", viewer.room_info["session"], key[:-1]):
            thief = self.join("Thief", requested_id=ghost.client_id, session=wrong)
            self.assertNotEqual(thief.client_id, ghost.client_id)
            thief.close()

        # The old connection is still open, as after a lost network.
        again = self.join("Alpha", requested_id=ghost.client_id, session=key)
        self.assertEqual(again.client_id, ghost.client_id)
        self.assertEqual(again.room_info["session"], key)
        self.assertIsNone(ghost.expect("NOTHING", 1))  # reads until the server closes it
        self.assertEqual(ghost.sock.recv(1), b"")
        again.send(dict(type="ENEMY_DEATH", sceneNum=10, roomNum=0, id=1))
        self.assertEqual(viewer.expect("ENEMY_DEATH")["clientId"], ghost.client_id)

    def test_session_stays_private(self):
        alpha = self.join("Alpha")
        viewer = self.join("Beta")
        alpha.send(dict(type="UPDATE_CLIENT_STATE", state=alpha.state))
        alpha.send(dict(type="PLAYER_UPDATE", sceneNum=10, roomNum=0, targetClientId=viewer.client_id))
        self.join("Gamma")
        alpha.send(dict(type="ENEMY_DEATH", sceneNum=10, roomNum=0, id=1))
        seen = b""
        while b"ENEMY_DEATH" not in seen:
            seen += recv_frame(viewer.sock, viewer.inflater)
        self.assertIn(b"ALL_CLIENT_STATE", seen)
        self.assertNotIn(alpha.room_info["session"].encode(), seen)
        self.assertNotIn(b"session", seen)
        self.assertNotIn(alpha.room_info["session"], self.log.read_text())

    def test_wrong_version(self):
        with socket.create_connection(("127.0.0.1", self.port), timeout=5) as sock:
            # The game sends more before it can know the answer. Unread data must not
            # make the close discard the reason.
            for packet in (dict(type="HANDSHAKE", room="default", clientId=0, state=dict(name="Old", version="OLD")),
                           dict(type="TIME_STATE", paused=True), dict(type="WORLD_STATE_REQUEST")):
                data = json.dumps(packet).encode()
                sock.sendall(struct.pack("<I", len(data)) + data)
            time.sleep(0.3)
            data = json.dumps(dict(type="HEARTBEAT")).encode()
            sock.sendall(struct.pack("<I", len(data)) + data)
            answer = json.loads(recv_frame(sock, new_inflater()))
            self.assertEqual(answer["type"], "SERVER_MESSAGE")
            self.assertIn("is required", answer["message"])
            self.assertEqual(sock.recv(1), b"")
        self.assertIn("refused a client: it has version 'OLD'", self.log.read_text())

    def test_buffered_frames_and_shutdown(self):
        client = self.join("Alpha")
        client.load_world()
        # More frames than a single poll handles. No later write wakes the server.
        batch = bytearray()
        for i in range(96):
            data = json.dumps(dict(type="WORLD_ITEM", key=str(i), item=1, cycle=client.cycle)).encode()
            batch.extend(struct.pack("<I", len(data)) + data)
        data = b'{"type":"WORLD_STATE_REQUEST"}'
        client.sock.sendall(batch + struct.pack("<I", len(data)) + data)
        self.assertEqual(len(client.expect("WORLD_STATE")["items"]), 96)
        for _ in range(100):
            room = json.loads(self.state.read_text())["rooms"]["default"]
            if len(room.get("world", {}).get("items", {})) == 96:
                break
            time.sleep(0.02)
        else:
            self.fail("no complete background save")
        client.item("last", 2)
        self.assertIn("last", client.load_world()["items"])
        self.stop_server()
        saved = json.loads(self.state.read_text())["rooms"]["default"]["world"]
        self.assertEqual(len(saved["items"]), 97)

    def test_save_failure_keeps_previous_file(self):
        original = self.state.read_bytes()
        # Block just the temporary file, even when running as root.
        self.state.with_suffix(".json.tmp").mkdir()
        client = self.join("Alpha")
        self.assertIn("cycle", client.load_world())
        self.expected_exit = 1
        self.stop_server()
        self.assertIn("state save failed", self.log.read_text())
        self.assertEqual(self.state.read_bytes(), original)

    def test_slow_reader(self):
        sender = self.join("Alpha")
        slow = self.join("Slow")
        slow.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        viewer = self.join("Beta")
        # Only Slow receives the large updates. Check the regular connection
        # and its compression stream throughout the backlog.
        for i in range(160):
            sender.send(dict(type="PLAYER_UPDATE", sceneNum=10, roomNum=0, targetClientId=slow.client_id,
                             data=base64.b64encode(os.urandom(65536)).decode()))
            if i % 8 == 7:
                sender.send(dict(type="NPC_UPDATE", sceneNum=10, index=i))
                self.assertEqual(viewer.expect("NPC_UPDATE")["index"], i)
                if "outgoing queue full" in self.log.read_text():
                    break
        self.assertIn("outgoing queue full", self.log.read_text())
        self.assertIn("cycle", viewer.load_world())
        self.assertIn("cycle", sender.load_world())


if __name__ == "__main__":
    unittest.main(verbosity=2)

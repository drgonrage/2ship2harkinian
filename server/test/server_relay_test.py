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

from mmo_proxy_test import WorldClient, recv_frame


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

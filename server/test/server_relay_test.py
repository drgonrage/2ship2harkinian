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


class ServerCase(unittest.TestCase):
    arguments = ()
    room_key = None

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.state = Path(temp.name) / "state.json"
        self.log = Path(temp.name) / "server.log"
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            self.port = probe.getsockname()[1]
        self.expected_exit = 0
        self.start_server()
        self.addCleanup(self.stop_server)

    def start_server(self):
        server = Path(__file__).resolve().parents[1] / "build" / "MMOnlineServer"
        if os.name == "nt":
            server = server.with_suffix(".exe")
        env = {name: value for name, value in os.environ.items() if name != "MMO_ROOM_KEY"}
        if self.room_key:
            env["MMO_ROOM_KEY"] = self.room_key
        with self.log.open("wb") as log:
            self.server = subprocess.Popen(
                [os.getenv("MMO_TEST_SERVER", server), "--port", str(self.port), "--state", self.state,
                 *self.arguments], env=env,
                stdout=log, stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0,
            )
        for _ in range(200):
            if self.state.exists() and b"istening" in self.log.read_bytes():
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


class ServerRelayTest(ServerCase):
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


class TimeVoteTest(ServerCase):
    arguments = ("--vote-seconds", "3")

    def start_vote(self, requester, kind="SOT"):
        requester.send(dict(type=kind + "_REQUEST"))
        requester.send(dict(type=kind + "_VOTE", agree=True))

    def set_loaded(self, client, loaded):
        client.state["isSaveLoaded"] = loaded
        client.send(dict(type="UPDATE_CLIENT_STATE", state=client.state))

    def test_late_player_is_asked(self):
        for kind, applied in (("SOT", "SOT_RESET"), ("SDT", "SDT_APPLY"), ("IST", "IST_APPLY")):
            with self.subTest(kind):
                alpha, beta = self.join("Alpha"), self.join("Beta")
                self.start_vote(alpha, kind)
                self.assertTrue(beta.expect(kind + "_PROMPT"))
                late = self.join("Late")
                self.assertEqual(late.expect(kind + "_PROMPT", 1)["requesterId"], alpha.client_id)
                beta.send(dict(type=kind + "_VOTE", agree=True))
                self.assertIsNone(alpha.expect(applied, 0.3), "the vote waits for the late player")
                late.send(dict(type=kind + "_VOTE", agree=True))
                self.assertTrue(alpha.expect(applied, 1))
                for client in (alpha, beta, late):
                    client.close()

    def test_loading_a_save_during_the_vote(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        gamma = self.join("Gamma")  # keeps the vote open
        self.set_loaded(beta, False)
        self.assertIn("cycle", beta.load_world())
        self.start_vote(alpha)
        self.assertIsNone(beta.expect("SOT_PROMPT", 0.3))
        self.set_loaded(beta, True)
        self.assertTrue(beta.expect("SOT_PROMPT", 1))
        self.assertIsNone(beta.expect("SOT_PROMPT", 0.3), "asked once")
        # Its game forgets the question with the save.
        self.set_loaded(beta, False)
        self.assertIn("cycle", beta.load_world())
        self.set_loaded(beta, True)
        self.assertTrue(beta.expect("SOT_PROMPT", 1))
        beta.send(dict(type="SOT_VOTE", agree=True))
        gamma.send(dict(type="SOT_VOTE", agree=True))
        self.assertTrue(alpha.expect("SOT_RESET", 1))

    def test_an_old_yes_does_not_count_for_a_new_player(self):
        alpha, beta, gamma = self.join("Alpha"), self.join("Beta"), self.join("Gamma")
        self.start_vote(alpha)
        beta.send(dict(type="SOT_VOTE", agree=True))
        beta.close()
        self.assertEqual(len(alpha.expect("ALL_CLIENT_STATE")["state"]), 2)
        again = self.join("Somebody", requested_id=beta.client_id)
        self.assertEqual(again.client_id, beta.client_id)
        self.assertTrue(again.expect("SOT_PROMPT", 1))
        gamma.send(dict(type="SOT_VOTE", agree=True))
        self.assertIsNone(alpha.expect("SOT_RESET", 0.3))
        again.send(dict(type="SOT_VOTE", agree=True))
        self.assertTrue(alpha.expect("SOT_RESET", 1))

    def test_timeout(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        self.start_vote(alpha)
        start = time.monotonic()
        for client in (alpha, beta):
            self.assertEqual(client.expect("SOT_CANCEL", 5).get("reason"), "timeout")
        self.assertGreater(time.monotonic() - start, 2.5)
        # A late answer changes nothing, and the next vote works. A no has no reason.
        beta.send(dict(type="SOT_VOTE", agree=True))
        self.assertIsNone(alpha.expect("SOT_RESET", 0.3))
        self.start_vote(alpha)
        self.assertTrue(beta.expect("SOT_PROMPT", 1))
        beta.send(dict(type="SOT_VOTE", agree=False))
        self.assertNotIn("reason", alpha.expect("SOT_CANCEL", 1))


class WorldChangeTest(ServerCase):
    """Lasting changes with a number, as the game sends them."""

    def change(self, client, seq, packet, sender="game-a", **fields):
        client.send_world(dict(packet, sender=sender, seq=seq, **fields))
        self.assertEqual(client.expect("WORLD_ACK", 1), dict(type="WORLD_ACK", seq=seq))

    def flags(self, *bits, word=0, scene=27, on=True, **fields):
        return dict(type="WORLD_FLAG", changes=[
            dict(scene=scene, word=word, bit=bit, on=on, **dict(dict(keep=False, dungeon=-1), **fields)) for bit in bits])

    def join_world(self, name, **kwargs):
        client = self.join(name, **kwargs)
        client.world = client.load_world()
        return client

    def sing(self, *clients):
        for client in clients:
            client.send(dict(type="SOT_REQUEST" if client is clients[0] else "HEARTBEAT"))
        for client in clients:
            client.send(dict(type="SOT_VOTE", agree=True))
        self.assertTrue(clients[0].expect("SOT_RESET", 2))

    def restart(self, edit=None):
        self.stop_server()
        state = json.loads(self.state.read_text())
        if edit:
            edit(state["rooms"]["default"])
            self.state.write_text(json.dumps(state))
        self.start_server()

    def test_a_repeated_change_counts_once(self):
        alpha, beta = self.join_world("Alpha"), self.join_world("Beta")
        self.assertIn("worldAck", alpha.room_info["features"])
        egg = dict(type="WORLD_EGG", count=1, add=True)
        self.change(alpha, 1, egg)
        self.change(alpha, 2, self.flags(3))
        self.change(alpha, 1, egg)
        self.assertEqual(beta.load_world()["eggs"], 1)
        # Beta turns the switch off. The old change of Alpha must not turn it on again.
        self.change(beta, 1, self.flags(3, on=False), sender="game-b")
        self.change(alpha, 2, self.flags(3))
        self.assertIs(beta.load_world()["scenes"]["27"]["0:3"]["on"], False)
        # Each game has its own numbers.
        self.change(beta, 2, egg, sender="game-b")
        self.assertEqual(alpha.load_world()["eggs"], 2)

    def test_still_known_after_a_restart(self):
        alpha = self.join_world("Alpha")
        egg = dict(type="WORLD_EGG", count=1, add=True)
        self.change(alpha, 7, egg)
        self.restart()
        alpha = self.join_world("Alpha")
        self.assertEqual(alpha.world["eggs"], 1)
        self.change(alpha, 7, egg)
        self.assertEqual(alpha.load_world()["eggs"], 1)
        self.change(alpha, 8, egg)
        self.assertEqual(alpha.load_world()["eggs"], 2)

    def test_the_key_of_a_game_stays_secret(self):
        alpha, beta = self.join_world("Alpha"), self.join_world("Beta")
        self.change(alpha, 1, dict(type="WORLD_ITEM", key="g:1:2", item=2, keep=True))
        self.change(alpha, 2, self.flags(1))
        for packet in (beta.expect("WORLD_ITEM"), beta.expect("WORLD_FLAG"), beta.load_world()):
            self.assertNotIn("game-a", json.dumps(packet))

    def test_after_the_song_of_time(self):
        alpha, beta = self.join_world("Alpha"), self.join_world("Beta")
        alpha.close()
        self.assertEqual(len(beta.expect("ALL_CLIENT_STATE")["state"]), 1)
        self.sing(beta)
        # Alpha comes back with changes of the last cycle: what stays after the song counts.
        old = self.join("Alpha")
        old.cycle = alpha.cycle
        self.change(old, 1, self.flags(1, keep=True))
        self.change(old, 2, self.flags(2))
        self.change(old, 3, dict(type="WORLD_ITEM", key="mask", item=60, keep=True))
        self.change(old, 4, dict(type="WORLD_ITEM", key="key", item=61, keep=False))
        self.change(old, 5, dict(type="WORLD_EGG", count=1, add=True))
        world = old.load_world()
        self.assertEqual(world["cycle"], alpha.cycle + 1)
        self.assertEqual(list(world["scenes"].get("27", {})), ["0:1"])
        self.assertEqual(list(world["items"]), ["mask"])
        self.assertNotIn("eggs", world)
        for client in (old, beta):
            client.close()

        # They were done before the song, so a moon crash keeps them. Changes of the
        # cycle that the moon ended do not count.
        def crash(room):
            room.update(visited=True, day=4, time=0x4000)
        self.restart(crash)
        late = self.join("Alpha")
        late.cycle = world["cycle"]
        self.change(late, 6, dict(type="WORLD_ITEM", key="late", item=62, keep=True))
        world = late.load_world()
        self.assertEqual(world["cycle"], alpha.cycle + 2)
        self.assertEqual(list(world["items"]), ["mask"])
        self.assertEqual(list(world["scenes"].get("27", {})), ["0:1"])

    def test_the_game_of_the_bombers_ends_with_the_day(self):
        self.join_world("Alpha").close()
        self.restart(lambda room: room.update(visited=True, day=2, time=0x6000))
        alpha = self.join_world("Alpha")
        # 85_02 is the game of the Bombers, 85_01 is not.
        self.change(alpha, 1, self.flags(1, 0, word=6, scene=85, day=1))
        self.assertEqual(list(alpha.load_world()["scenes"]["85"]), ["6:0"])
        self.change(alpha, 2, self.flags(1, word=6, scene=85, day=2))
        self.assertIn("6:1", alpha.load_world()["scenes"]["85"])

    def test_an_older_game(self):
        alpha = self.join_world("Alpha")
        alpha.egg(1)
        alpha.egg(2)
        self.assertEqual(alpha.load_world()["eggs"], 2)
        alpha.egg(3)
        self.assertIsNone(alpha.expect("WORLD_ACK", 0.3))


class PlayerRelayTest(ServerCase):
    def test_one_update_for_everybody_in_the_scene(self):
        sender = self.join("Alpha")
        near = [self.join("Beta"), self.join("Gamma", game_room=1)]
        far = [self.join("Delta", scene=11), self.join("Epsilon", room="other"), self.join("Zeta")]
        far[2].state["isSaveLoaded"] = False
        far[2].send(dict(type="UPDATE_CLIENT_STATE", state=far[2].state))
        self.assertIn("cycle", far[2].load_world())
        self.assertIn("playerRelay", sender.room_info["features"])
        sender.send(dict(type="PLAYER_UPDATE", clientId=99, sceneNum=10, roomNum=0, index=1))
        for viewer in near:
            packet = viewer.expect("PLAYER_UPDATE", 1)
            self.assertEqual((packet["clientId"], packet["index"]), (sender.client_id, 1))
        for viewer in (*far, sender):
            self.assertIsNone(viewer.expect("PLAYER_UPDATE", 0.2), viewer.name)


class RoomKeyTest(ServerCase):
    arguments = ("--one-room",)
    room_key = "0123456789abcdef"

    def claim(self, name, room, **fields):
        return self.join(name, room=room, handshake=dict(roomOwner=True, **fields))

    def test_only_the_key_makes_an_owner(self):
        host = self.claim("Host", "home", roomKey=self.room_key)
        guest = self.join("Guest", room="elsewhere")
        self.assertEqual(guest.room_info["room"], "home")
        for fields in ({}, dict(roomKey=""), dict(roomKey="wrong")):
            thief = self.claim("Thief", "trap", **fields)
            self.assertEqual(thief.room_info["room"], "home")
        self.assertIn("cycle", guest.load_world())  # still connected
        # The real host still moves everybody.
        self.claim("Host", "second", roomKey=self.room_key)
        self.assertEqual(self.join("Guest", room="x").room_info["room"], "second")
        self.assertNotIn(self.room_key, self.log.read_text())
        self.assertIn("Thief is not the room owner", self.log.read_text())
        host.close()


class NoRoomKeyTest(ServerCase):
    arguments = ("--one-room",)

    def test_nobody_replaces_an_owner_who_is_here(self):
        host = self.join("Host", room="home", handshake=dict(roomOwner=True))
        thief = self.join("Thief", room="trap", handshake=dict(roomOwner=True))
        self.assertEqual(thief.room_info["room"], "home")
        # The host itself may come back while its old connection is still open.
        again = self.join("Host", room="new", requested_id=host.client_id, session=host.room_info["session"],
                          handshake=dict(roomOwner=True))
        self.assertEqual(again.room_info["room"], "new")


if __name__ == "__main__":
    unittest.main(verbosity=2)

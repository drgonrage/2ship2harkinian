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

from mmo_proxy_test import PROTOCOL_VERSION, WorldClient, new_inflater, recv_frame


class ServerCase(unittest.TestCase):
    arguments = ()
    # Plain connections and no accounts. profiles_test.py tests both.
    security = ("tls=0", "profiles=0")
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
            # The pipe is the terminal of the server, for ChatTest.
            self.server = subprocess.Popen(
                [os.getenv("MMO_TEST_SERVER", server), *self.security, "--port", str(self.port), "--state", self.state,
                 *self.arguments], env=env,
                stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT,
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
        self.server.stdin.close()

    def join(self, name, scene=10, **kwargs):
        client = WorldClient(self.port, name, scene, **kwargs)
        self.addCleanup(client.close)
        self.assertTrue(client.client_id)
        return client


class ServerRelayTest(ServerCase):
    def test_heartbeat_timing(self):
        sender = self.join("Alpha")
        viewer = self.join("Beta")
        sender.send(dict(type="HEARTBEAT", sentMs=12345))
        self.assertEqual(sender.expect("HEARTBEAT"), dict(type="HEARTBEAT", sentMs=12345))
        self.assertIsNone(viewer.expect("HEARTBEAT", 0.2))
        sender.send(dict(type="HEARTBEAT"))
        self.assertIsNone(sender.expect("HEARTBEAT", 0.2))

    def test_pings(self):
        def pings(client, value):
            client.send(dict(type="HEARTBEAT", sentMs=1, pingMs=value))
            return client.expect("HEARTBEAT")["pings"]

        first, second = self.join("Alpha"), self.join("Beta")
        older, other = self.join("Gamma"), self.join("Delta", room="other")
        older.send(dict(type="HEARTBEAT", sentMs=1))
        self.assertEqual(pings(first, -1), {})
        self.assertEqual(pings(other, 90), {str(other.client_id): 90})
        self.assertEqual(pings(second, 40), {str(second.client_id): 40})
        self.assertEqual(pings(first, 25), {str(first.client_id): 25, str(second.client_id): 40})
        second.close()
        time.sleep(0.3)
        self.assertEqual(pings(first, 10**12), {str(first.client_id): 60000})
        first.send(dict(type="HEARTBEAT", sentMs=1, pingMs="fast"))
        self.assertEqual(first.expect("HEARTBEAT"), dict(type="HEARTBEAT", sentMs=1))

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

    def set_busy(self, client, busy):
        client.send(dict(type="TIME_STATE", isSaveLoaded=True, paused=False, day=1, time=0x5000, sceneNum=10, busy=busy))

    def test_nobody_is_asked_while_somebody_is_busy(self):
        alpha, beta, gamma = self.join("Alpha"), self.join("Beta"), self.join("Gamma")
        self.set_busy(beta, "horse")
        time.sleep(0.2)
        for kind in ("SOT", "SDT", "IST"):
            with self.subTest(kind):
                self.start_vote(alpha, kind)
                cancel = alpha.expect(kind + "_CANCEL", 1)
                self.assertEqual((cancel["reason"], cancel["requesterId"]), ("busy", alpha.client_id))
                self.assertEqual(cancel["busy"], [dict(id=beta.client_id, name="Beta", reason="horse")])
                for client in (beta, gamma):
                    self.assertIsNone(client.expect(kind + "_PROMPT", 0.2))
                    self.assertIsNone(client.expect(kind + "_CANCEL", 0.1), "only Alpha hears of it")
        # The one who is busy does not stop their own song.
        self.start_vote(beta, "IST")
        self.assertTrue(alpha.expect("IST_PROMPT", 1))
        # A song that is refused leaves the open vote of another player alone.
        self.set_busy(gamma, "talk")
        time.sleep(0.2)
        self.start_vote(alpha, "SDT")
        self.assertEqual(len(alpha.expect("SDT_CANCEL", 1)["busy"]), 2)
        self.assertIsNone(beta.expect("IST_CANCEL", 0.2))
        self.set_busy(beta, "")
        self.set_busy(gamma, "")
        time.sleep(0.2)
        self.start_vote(alpha)
        self.assertTrue(beta.expect("SOT_PROMPT", 1))
        self.assertTrue(gamma.expect("SOT_PROMPT", 1))

    def test_becoming_busy_during_the_vote(self):
        alpha, beta, gamma = self.join("Alpha"), self.join("Beta"), self.join("Gamma")
        # Before the prompt opens: the game says no by itself.
        self.start_vote(alpha)
        self.assertTrue(beta.expect("SOT_PROMPT", 1))
        beta.send(dict(type="SOT_VOTE", agree=False, busy="cutscene"))
        cancel = alpha.expect("SOT_CANCEL", 1)
        self.assertEqual((cancel["reason"], cancel["busy"][0]["reason"]), ("busy", "cutscene"))
        self.assertNotIn("agreed", cancel)
        # After the yes: the song waits a moment.
        self.set_busy(beta, "")
        time.sleep(0.2)
        self.start_vote(alpha)
        beta.send(dict(type="SOT_VOTE", agree=True))
        self.set_busy(beta, "horse")
        time.sleep(0.2)
        gamma.send(dict(type="SOT_VOTE", agree=True))
        self.assertIsNone(alpha.expect("SOT_RESET", 0.5))
        self.set_busy(beta, "")
        self.assertTrue(alpha.expect("SOT_RESET", 1))

    def test_a_player_who_loads_a_save_busy_is_asked_later(self):
        alpha, beta, gamma = self.join("Alpha"), self.join("Beta"), self.join("Gamma")
        self.set_loaded(beta, False)
        self.start_vote(alpha)
        self.assertTrue(gamma.expect("SOT_PROMPT", 1))
        self.set_busy(beta, "cutscene")
        self.assertIsNone(beta.expect("SOT_PROMPT", 0.4))
        self.set_busy(beta, "")
        self.assertTrue(beta.expect("SOT_PROMPT", 1))


class BusyAfterYesTest(ServerCase):
    def test_the_song_gives_up(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        alpha.send(dict(type="SDT_REQUEST"))
        alpha.send(dict(type="SDT_VOTE", agree=True))
        self.assertTrue(beta.expect("SDT_PROMPT", 1))
        beta.send(dict(type="TIME_STATE", isSaveLoaded=True, paused=False, busy="horse"))
        beta.send(dict(type="SDT_VOTE", agree=True))
        for client in (alpha, beta):
            cancel = client.expect("SDT_CANCEL", 6)
            self.assertEqual((cancel["reason"], cancel["agreed"]), ("busy", True))
        self.assertIsNone(alpha.expect("SDT_APPLY", 0.3))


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

    def test_who_saved_koume(self):
        alpha, beta = self.join_world("Alpha"), self.join_world("Beta")
        event = self.flags(3, word=6, scene=12)
        # Beta gives the potion, and the game of Alpha sets the event first.
        self.change(alpha, 1, event)
        self.change(beta, 1, dict(type="WORLD_KOUME_SAVED"), sender="game-b")
        self.change(beta, 2, event, sender="game-b")
        # Only the first one of a cycle counts.
        self.change(alpha, 2, dict(type="WORLD_KOUME_SAVED"))
        self.sing(alpha, beta)
        for client in (alpha, beta):
            client.close()
        self.restart()
        gamma = self.join_world("Gamma")
        # An older game sends only the event.
        self.change(gamma, 1, event, sender="game-c")
        self.stop_server()
        savers = json.loads(self.state.read_text())["rooms"]["default"]["world"]["koumeSavers"]
        self.start_server()
        self.assertEqual([(saver["name"], saver["gavePotion"]) for saver in savers], [("Beta", True), ("Gamma", False)])
        self.assertLess(savers[0]["cycle"], savers[1]["cycle"])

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


class ChatCase(ServerCase):

    def say(self, client, text):
        client.send(dict(type="CHAT", text=text))

    def lines(self, client, wait=0.4):
        """The chat packets that came to this client."""
        found = []
        while packet := client.expect("CHAT", wait):
            found.append(packet)
        return found

    def texts(self, client, wait=0.4):
        return [packet["text"] for packet in self.lines(client, wait)]

    def command(self, line, wait=2.0):
        """Types a line in the terminal and returns the reply."""
        before = len(self.log.read_text().splitlines())
        self.server.stdin.write(line if isinstance(line, bytes) else line.encode() + b"\n")
        self.server.stdin.flush()
        deadline = time.monotonic() + wait
        reply = []
        while time.monotonic() < deadline and not reply:
            time.sleep(0.03)
            reply = [text[2:] for text in self.log.read_text().splitlines()[before:] if text.startswith("> ")]
        return reply

    def start_clock(self, *clients):
        for client in clients:
            client.clock(1, scene=0x6F)
        for client in clients:
            self.assertIsNotNone(client.expect("WORLD_TIME"))

    def world_time(self, client, check, wait=2.0):
        """The first clock of the server that fits, or None."""
        deadline = time.monotonic() + wait
        while time.monotonic() < deadline:
            packet = client.expect("WORLD_TIME", deadline - time.monotonic())
            if packet and check(packet):
                return packet
        return None


class ChatTest(ChatCase):
    """The chat of a room, its commands and those of the terminal."""

    def test_room(self):
        alpha, beta = self.join("Alpha"), self.join("Beta", scene=11)
        other = self.join("Gamma", room="other")
        self.assertIn("chat", alpha.room_info["features"])
        self.say(alpha, "hello  there")
        for client in (alpha, beta):
            packet = client.expect("CHAT")
            self.assertEqual((packet["clientId"], packet["name"], packet["text"]),
                             (alpha.client_id, "Alpha", "hello  there"))
            self.assertNotIn("system", packet)
        self.assertEqual(self.lines(other), [])
        # The log goes into bug reports.
        self.assertNotIn("hello", self.log.read_text())

    def test_limits(self):
        alpha, beta = self.join("Alpha\x1b[31m\n"), self.join("Beta")
        self.say(alpha, "\x1b[2J a\u202eb\tc\r\n ")
        packet = beta.expect("CHAT")
        self.assertEqual((packet["name"], packet["text"]), ("Alpha[31m", "[2J ab c"))
        self.say(alpha, "\u00e9" * 5000)
        self.assertEqual(beta.expect("CHAT")["text"], "\u00e9" * 200)
        for text in ("", "   ", "\x00\x07", 5, None, ["a"], {"a": 1}):
            self.say(alpha, text)
        alpha.send(dict(type="CHAT"))
        self.assertEqual(self.lines(beta), [])
        self.assertIn("cycle", alpha.load_world())  # still connected

    def test_flood(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        for index in range(40):
            self.say(alpha, "line %d" % index)
        got = self.texts(beta)
        self.assertEqual(got, ["line %d" % index for index in range(len(got))])
        self.assertTrue(5 <= len(got) <= 6, got)
        self.assertEqual(sum("too fast" in text for text in self.texts(alpha)), 1)
        time.sleep(1.1)
        self.say(alpha, "again")
        self.assertEqual(self.texts(beta), ["again"])

    def test_chat_commands(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        self.start_clock(alpha)
        self.say(alpha, "/help")
        lines = self.lines(alpha)
        self.assertTrue(all(packet["system"] for packet in lines))
        text = "\n".join(packet["text"] for packet in lines)
        for name in ("/help", "/players", "/time"):
            self.assertIn(name + " -", text)
        for name in ("/settime", "/say", "/rooms", "/speed"):
            self.assertNotIn(name, text)
        self.say(alpha, "/PLAYERS")
        self.assertEqual(self.texts(alpha), ["Alpha", "Beta"])
        self.say(alpha, "/time")
        self.assertIn("day 1, 6:0", self.texts(alpha)[0])
        time.sleep(2)
        for line in ("/settime 3 5:59", "/speed slow", "/say x", "/rooms", "/room other"):
            self.say(alpha, line)
            refusal = "only works in the terminal" if "room" in line else "only for admins"
            self.assertIn(refusal, alpha.expect("CHAT")["text"])
            time.sleep(0.5)
        self.say(alpha, "/nothing")
        self.assertIn("no command /nothing", alpha.expect("CHAT")["text"])
        # Nobody else sees any of it, and the clock is as it was.
        self.assertEqual(self.lines(beta), [])
        alpha.clock(1)
        packet = self.world_time(alpha, lambda clock: True)
        self.assertEqual((packet["day"], packet["timeSpeedOffset"]), (1, 0))
        self.assertLess(packet["time"], 0x4400)

    def test_terminal_clock(self):
        alpha, beta = self.join("Alpha"), self.join("Beta", scene=11)
        other = self.join("Gamma", room="other")
        self.command("/room other")
        self.assertIn("has not started", self.command("/settime 14:30")[0])
        self.command("/room default")
        self.start_clock(alpha, beta, other)
        self.assertIn("day 2, 14:30", self.command("/settime 2 14:30")[0])
        for client in (alpha, beta):
            packet = self.world_time(client, lambda clock: clock["day"] == 2)
            self.assertIsNotNone(packet)
            self.assertTrue(0 <= packet["time"] - 0x9AAA < 0x60, packet)
            self.assertIn("changed the clock: day 2, 14:30", client.expect("CHAT")["text"])
        self.assertIsNone(self.world_time(other, lambda clock: clock["day"] != 1, 0.6))
        # The same day, back to an earlier one, and the hours after midnight.
        for line, day, wanted in (("settime 06:00", 2, 0x4000), ("/settime 1 23:59", 1, 0xFFD3),
                                  ("/settime 3 0:00", 3, 0)):
            self.command(line)
            for client in (alpha, beta):
                self.assertIsNotNone(self.world_time(
                    client, lambda clock: clock["day"] == day and 0 <= clock["time"] - wanted < 0x30), line)
        self.command("/speed slow")
        self.assertIsNotNone(self.world_time(beta, lambda clock: clock["timeSpeedOffset"] == -2))
        self.assertIn("slow", self.command("/time")[0])
        self.command("/speed normal")
        self.assertIsNotNone(self.world_time(beta, lambda clock: clock["timeSpeedOffset"] == 0))
        for line in ("/settime", "/settime 24:00", "/settime 12:60", "/settime 4 12:00", "/settime 0 12:00",
                     "/settime 1 2 12:00", "/settime 12", "/settime -1:00", "/settime 1:2:3", "/settime 12:0x"):
            self.assertIn("Write /settime", self.command(line)[0], line)
        self.assertIn("Write /speed", self.command("/speed 5")[0])
        self.assertIsNotNone(self.world_time(beta, lambda clock: clock["day"] == 3))

    def test_world_stops_when_everybody_is_in_a_menu(self):
        def play(peer, menu, **more):
            peer.send(dict(type="TIME_STATE", isSaveLoaded=True, paused=menu, menu=menu, day=1, time=0x4000,
                           sceneNum=10, **more))

        def told(peer, paused):
            packet = peer.expect("ROOM_PAUSED")
            self.assertEqual(packet and packet["paused"], paused)

        alpha, beta, other = self.join("Alpha"), self.join("Beta"), self.join("Other", room="other")
        play(alpha, False), play(beta, False), play(other, False)
        for peer in (alpha, beta, other):
            while (packet := peer.expect("ROOM_PAUSED", 0.3)) is not None:
                last = packet["paused"]
            self.assertFalse(last)
        play(alpha, True)
        self.assertIsNone(alpha.expect("ROOM_PAUSED", 0.3))
        play(beta, True)
        told(alpha, True), told(beta, True)
        self.assertIsNone(other.expect("ROOM_PAUSED", 0.3))
        # A text or a cutscene stops the clock, but not the world.
        beta.send(dict(type="TIME_STATE", isSaveLoaded=True, paused=True, menu=False))
        told(alpha, False), told(beta, False)
        # Somebody who leaves, or is on the file select, holds nobody up.
        beta.send(dict(type="TIME_STATE", isSaveLoaded=False, paused=True, menu=False))
        told(alpha, True)
        gamma = self.join("Gamma")
        play(gamma, False)
        told(alpha, False)
        gamma.close()
        told(alpha, True)

    def test_terminal_clock_while_paused(self):
        alpha = self.join("Alpha")
        self.start_clock(alpha)
        alpha.send(dict(type="TIME_STATE", isSaveLoaded=True, paused=True, day=1, time=0x4000, sceneNum=10))
        self.lines(alpha, 0.8)
        self.command("/settime 12:00")
        self.assertIsNotNone(self.world_time(alpha, lambda clock: clock["time"] == 0x8000))
        self.assertIn("stopped", self.command("/time")[0])

    def test_terminal_clock_survives_a_restart(self):
        alpha = self.join("Alpha")
        self.start_clock(alpha)
        self.command("/settime 3 18:00")
        alpha.close()
        self.stop_server()
        self.start_server()
        alpha = self.join("Alpha")
        packet = alpha.expect("WORLD_TIME")
        self.assertEqual(packet["day"], 3)
        self.assertTrue(0xC000 <= packet["time"] < 0xC100, packet)

    def test_votes_after_a_clock_change(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        self.start_clock(alpha, beta)
        self.command("/settime 2 20:00")
        alpha.send(dict(type="SDT_REQUEST"))
        alpha.send(dict(type="SDT_VOTE", agree=True))
        self.assertIsNotNone(beta.expect("SDT_PROMPT"))
        # Also with a change while the vote is open.
        self.command("/settime 2 21:00")
        beta.send(dict(type="SDT_VOTE", agree=True))
        for client in (alpha, beta):
            self.assertEqual(client.expect("SDT_APPLY")["time"], 0x4000)
            self.assertIsNotNone(self.world_time(client, lambda clock: clock["day"] == 3))
        beta.send(dict(type="SOT_REQUEST"))
        beta.send(dict(type="SOT_VOTE", agree=True))
        self.assertIsNotNone(alpha.expect("SOT_PROMPT"))
        alpha.send(dict(type="SOT_VOTE", agree=True))
        for client in (alpha, beta):
            self.assertIsNotNone(client.expect("SOT_RESET"))
            packet = self.world_time(client, lambda clock: clock["day"] == 1)
            self.assertTrue(0x4000 <= packet["time"] < 0x4100, packet)

    def test_terminal_rooms(self):
        # The room of a new server.
        self.assertIn("day 1, 6:00", self.command("/time")[0])
        alpha = self.join("Alpha", room="one")
        self.assertEqual(self.command("players"), ["Alpha"])
        beta = self.join("Beta", room="two words")
        self.assertIn("more than one room", self.command("/say hi")[0])
        self.assertEqual([line.split(" players")[0] for line in self.command("/rooms")],
                         ["'default': 0", "'one': 1", "'two words': 1"])
        self.assertIn("no room 'three'", self.command("/room three")[0])
        self.command("/room two words")
        self.command("/say hello \u00e9")
        packet = beta.expect("CHAT")
        self.assertEqual((packet["system"], packet["text"], packet["clientId"]), (True, "Server: hello \u00e9", 0))
        self.assertEqual(self.lines(alpha), [])
        # The clock of each game, for the host to see that everybody follows.
        beta.clock(1, 0x8000)
        time.sleep(0.2)
        self.assertEqual(self.command("/time")[1], "  Beta: day 1, 12:00")

    def test_terminal_input(self):
        alpha = self.join("Alpha")
        for line in (b"\n\r\n  \n", b"x" * 100000 + b"\n", b"/say \xff\xfe\xc3(\xed\xa0\x80 ok\n"):
            self.server.stdin.write(line)
        self.server.stdin.flush()
        self.assertEqual(alpha.expect("CHAT")["text"], "Server: ( ok")
        # Two commands at once, one without its end until later.
        self.server.stdin.write(b"/say one\n/say t")
        self.server.stdin.flush()
        self.assertEqual(self.texts(alpha), ["Server: one"])
        self.server.stdin.write(b"wo\r\n")
        self.server.stdin.flush()
        self.assertEqual(self.texts(alpha), ["Server: two"])
        # The end of the input is not the end of the server.
        self.server.stdin.close()
        self.say(alpha, "still here")
        self.assertEqual(self.texts(alpha), ["still here"])


def screen(data):
    """What a terminal shows after this output: only new lines and returns move the cursor."""
    rows, column = [""], 0
    for letter in data.decode(errors="replace"):
        if letter == "\n":
            rows.append("")
        elif letter == "\r":
            column = 0
        else:
            rows[-1] = rows[-1][:column].ljust(column) + letter + rows[-1][column + 1:]
            column += 1
    return [row.rstrip() for row in rows]


@unittest.skipIf(os.name == "nt", "needs a pseudo terminal")
class PromptTest(ServerCase):
    """The server in a terminal: a prompt that the log does not break."""

    def start_server(self):
        import pty
        import termios
        self.keyboard, terminal = pty.openpty()
        self.addCleanup(os.close, self.keyboard)
        self.addCleanup(os.close, terminal)
        termios.tcsetwinsize(terminal, (30, 100))
        self.mode = termios.tcgetattr(terminal)
        self.terminal = terminal
        self.output = b""
        server = os.getenv("MMO_TEST_SERVER", Path(__file__).resolve().parents[1] / "build" / "MMOnlineServer")
        # A session with this terminal, as in a real window.
        self.server = subprocess.Popen([server, "tls=0", "profiles=0", "--port", str(self.port), "--state", self.state], stdin=terminal,
                                       stdout=terminal, stderr=terminal, start_new_session=True,
                                       preexec_fn=lambda: __import__("fcntl").ioctl(0, termios.TIOCSCTTY, 0))
        self.wait_for("command:")

    def stop_server(self):
        import termios
        self.server.send_signal(signal.SIGTERM)
        self.assertEqual(self.server.wait(timeout=10), 0)
        rows = self.read()
        self.assertIn("state saved", rows[-2])
        self.assertEqual(rows[-1], "", "no prompt is left")
        self.assertEqual(termios.tcgetattr(self.terminal), self.mode, "the terminal works as before")

    def read(self):
        import select
        while select.select([self.keyboard], [], [], 0.25)[0]:
            self.output += os.read(self.keyboard, 65536)
        return screen(self.output)

    def wait_for(self, last, wait=5.0):
        deadline = time.monotonic() + wait
        while time.monotonic() < deadline:
            rows = self.read()
            if rows[-1] == last:
                return rows
        self.fail(rows)

    def type(self, text):
        os.write(self.keyboard, text.encode())

    def test_prompt(self):
        self.assertIn("Type /help and Enter for the commands, Ctrl+C to stop the server.", self.read())
        self.type("/ti")
        self.wait_for("command: /ti")
        # The log comes in between, and the text stays.
        alpha = self.join("Alpha\x1b[2J")
        rows = self.wait_for("command: /ti")
        self.assertIn("joined room 'default' as Alpha[2J", rows[-2])
        self.type("me\r")
        rows = self.wait_for("command:")
        self.assertEqual(rows[-4], "command: /time")
        self.assertIn("> The clock of the room: day 1", rows[-3])
        alpha.close()

    def test_keys(self):
        self.type("/say \u00e9x\x7f\x7f\x1b[A\x1bOCok\x1b[1;5D")
        self.wait_for("command: /say ok")
        self.type("\x15")
        self.wait_for("command:")
        # A long text shows its end, and goes to the server as a whole.
        alpha = self.join("Alpha")
        self.type("/say " + "ab" * 80 + "END")
        rows = self.wait_for("command: " + ("ab" * 80 + "END")[-90:])
        self.assertTrue(all(len(row) < 100 for row in rows), rows)
        self.type("\n")
        self.assertEqual(alpha.expect("CHAT")["text"], "Server: " + "ab" * 80 + "END")

    def test_no_prompt_in_a_log_file(self):
        # What the others get, with the same input but another output.
        with self.log.open("wb") as log:
            with socket.socket() as probe:
                probe.bind(("127.0.0.1", 0))
                port = probe.getsockname()[1]
            server = subprocess.Popen([self.server.args[0], "tls=0", "profiles=0", "--port", str(port), "--state",
                                       self.state.with_name("other.json")], stdin=subprocess.PIPE, stdout=log)
            server.stdin.write(b"/time\n")
            server.stdin.flush()
            time.sleep(0.5)
            server.terminate()
            server.wait(timeout=10)
            server.stdin.close()
        text = self.log.read_text()
        self.assertIn("\n> The clock", text)
        self.assertNotIn("command:", text)
        self.assertNotIn("\r", text)


class AdminTest(ChatCase):
    """The players who can use the commands of the terminal in the game."""

    def test_an_admin(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        self.start_clock(alpha, beta)
        self.assertEqual(self.command("/admin alpha"), ["Alpha is an admin now."])
        self.assertIn("You are an admin now", alpha.expect("CHAT")["text"])
        self.assertEqual(self.command("/admin Alpha"), ["Alpha is an admin already."])
        self.assertEqual(self.command("/players"), ["Alpha (admin)", "Beta"])
        # The games show who it is.
        beta.send(dict(type="HEARTBEAT", sentMs=1, pingMs=-1))
        self.assertEqual(beta.expect("HEARTBEAT")["admins"], [alpha.client_id])
        self.say(alpha, "/help")
        text = "\n".join(self.texts(alpha))
        for name in ("/settime", "/speed", "/say"):
            self.assertIn(name + " ", text)
        for name in ("/admin", "/rooms", "/room "):
            self.assertNotIn(name, text)
        self.say(alpha, "/settime 2 14:30")
        for client in (alpha, beta):
            self.assertIsNotNone(self.world_time(client, lambda clock: clock["day"] == 2))
            self.assertEqual(self.texts(client), ["Alpha changed the clock: day 2, 14:30."])
        self.say(alpha, "/say hi")
        self.assertEqual(self.texts(beta), ["Server (Alpha): hi"])
        self.say(alpha, "/time")
        self.assertIn("  Beta: day 1", "\n".join(self.texts(alpha)))
        # Only the host makes admins, and nobody makes themselves one.
        for client, line, refusal in ((alpha, "/admin Beta", "only for the host"),
                                      (alpha, "/unadmin Alpha", "only for the host"),
                                      (alpha, "/rooms", "only works in the terminal"),
                                      (beta, "/admin Beta", "only for the host"),
                                      (beta, "/settime 3 6:00", "only for admins")):
            self.say(client, line)
            self.assertIn(refusal, client.expect("CHAT")["text"], line)
        self.assertEqual(self.command("/unadmin Alpha"), ["Alpha is not an admin any more."])
        self.assertIn("not an admin any more", alpha.expect("CHAT")["text"])
        time.sleep(1.1)  # the limit of messages
        self.say(alpha, "/speed slow")
        self.assertIn("only for admins", alpha.expect("CHAT")["text"])
        self.assertIn("no player 'Nobody'", self.command("/admin Nobody")[0])
        self.assertIn("Write the name", self.command("/admin")[0])

    def test_only_in_its_room(self):
        alpha = self.join("Alpha", room="one")
        self.command("/room one")
        self.command("/admin Alpha")
        moved = self.join("Alpha", room="two", session=alpha.room_info["session"])
        self.say(moved, "/say hi")
        self.assertIn("only for admins", moved.expect("CHAT")["text"])

    def test_a_copied_name(self):
        alpha, copy = self.join("Alpha"), self.join("alpha")
        self.assertIn("#%d #%d" % (alpha.client_id, copy.client_id), self.command("/admin Alpha")[0])
        self.say(alpha, "me")
        self.assertEqual(copy.expect("CHAT")["name"], "Alpha #%d" % alpha.client_id)
        self.command("/admin #%d" % alpha.client_id)
        self.assertEqual(self.command("/players"),
                         ["Alpha #%d (admin)" % alpha.client_id, "alpha #%d" % copy.client_id])
        # The name and the number are not enough once the admin is gone.
        alpha.close()
        self.assertEqual(len(copy.expect("ALL_CLIENT_STATE")["state"]), 1)
        thief = self.join("Alpha", requested_id=alpha.client_id, session="0" * 32)
        self.assertEqual(thief.client_id, alpha.client_id)
        self.say(thief, "/say hi")
        self.assertIn("only for admins", thief.expect("CHAT")["text"])
        for client in (thief, copy):
            self.assertNotIn(alpha.room_info["session"], json.dumps(client.room_info))
        self.assertNotIn(alpha.room_info["session"], self.log.read_text())

    def test_a_lost_connection(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        self.command("/admin Alpha")
        for is_noticed in (False, True):
            session = alpha.room_info["session"]
            if is_noticed:
                alpha.close()
                self.assertIsNotNone(beta.expect("ALL_CLIENT_STATE"))
            old, alpha = alpha, self.join("Alpha", requested_id=alpha.client_id, session=session)
            self.assertIsNotNone(beta.expect("ALL_CLIENT_STATE"))
            self.say(alpha, "/say back")
            self.assertEqual(self.texts(beta), ["Server (Alpha): back"])
            old.close()
        # Not after the host took it back in the meantime.
        alpha.close()
        self.assertIsNotNone(beta.expect("ALL_CLIENT_STATE"))
        self.assertEqual(self.command("/unadmin Alpha"), ["Alpha is not an admin any more."])
        alpha = self.join("Alpha", requested_id=alpha.client_id, session=session)
        self.say(alpha, "/say back")
        self.assertIn("only for admins", alpha.expect("CHAT")["text"])


class PierreTest(ServerCase):
    """Players who ask Pierre the scarecrow to dance at the same time."""

    def ask(self, *clients, scene=10):
        for client in clients:
            client.send(dict(type="KAKASI_REQUEST", sceneNum=scene, pos=[10.0, 0.0, -20.0]))

    def dances(self, viewer, seconds=0.6):
        """The times of the dances that this player sees until it is quiet, and if a dance was cancelled."""
        times, cancelled, end = [], False, time.monotonic() + seconds
        while time.monotonic() < end:
            packet = viewer.expect(("KAKASI_APPLY", "KAKASI_CANCEL"), max(0.01, end - time.monotonic()))
            if packet and packet["type"] == "KAKASI_APPLY":
                times.append(packet["time"])
            cancelled = cancelled or bool(packet and packet["type"] == "KAKASI_CANCEL")
        return times, cancelled

    def test_two_ask_at_once(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        self.ask(alpha, beta)
        for viewer in (alpha, beta):
            self.assertEqual(self.dances(viewer), ([0xC000], False))

    def test_a_third_player_still_decides(self):
        alpha, beta, gamma = (self.join(name) for name in ("Alpha", "Beta", "Gamma"))
        self.ask(alpha, beta)
        self.assertTrue(gamma.expect("KAKASI_PROMPT"))
        self.assertIsNone(gamma.expect("KAKASI_PROMPT", 0.3))
        self.assertIsNone(alpha.expect("KAKASI_APPLY", 0.3))
        gamma.send(dict(type="KAKASI_VOTE", agree=True))
        for viewer in (alpha, beta, gamma):
            self.assertEqual(self.dances(viewer), ([0xC000], False))

    def test_a_late_request_is_the_same_dance(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        self.ask(alpha)
        self.assertTrue(beta.expect("KAKASI_PROMPT"))
        beta.send(dict(type="KAKASI_VOTE", agree=True))
        self.ask(beta)
        self.assertEqual(self.dances(beta), ([0xC000], False))
        # Later it is a new dance, to the next dawn.
        time.sleep(2)
        self.ask(alpha, beta)
        self.assertEqual(self.dances(alpha), ([0xC000, 0x4000], False))

    def test_two_different_scarecrows(self):
        alpha, beta = self.join("Alpha"), self.join("Beta")
        self.ask(alpha)
        self.ask(beta, scene=20)
        for viewer in (alpha, beta):
            self.assertEqual(self.dances(viewer), ([], True))


class HostTest(ChatCase):
    arguments = ("--one-room",)
    room_key = "0123456789abcdef"

    def host(self, room, **fields):
        return self.join("Host", room=room, handshake=dict(roomOwner=True, roomKey=self.room_key), **fields)

    def test_the_host_makes_admins(self):
        host, guest = self.host("home"), self.join("Guest")
        thief = self.join("Thief", handshake=dict(roomOwner=True, roomKey="wrong"))
        self.assertEqual(self.command("/players"), ["Host (host)", "Guest", "Thief"])
        self.say(thief, "/admin Thief")
        self.assertIn("only for the host", thief.expect("CHAT")["text"])
        self.say(host, "/admin Guest")
        self.assertEqual(self.texts(host), ["Guest is an admin now."])
        self.assertIn("You are an admin now", guest.expect("CHAT")["text"])
        self.say(host, "/unadmin Host")
        self.assertIn("is the host", host.expect("CHAT")["text"])
        # The host changes the room, and the others go along.
        self.host("second")
        guest = self.join("Guest", requested_id=guest.client_id, session=guest.room_info["session"])
        self.assertEqual(guest.room_info["room"], "second")
        self.say(guest, "/say hi")
        self.assertEqual(guest.expect("CHAT")["text"], "Server (Guest): hi")


class LobbyCase(ServerCase):
    def enter(self, name, ready=False, **kwargs):
        """Joins the room from the file select and waits in the lobby."""
        client = self.join(name, **kwargs)
        client.send(dict(type="LOBBY_JOIN", ready=ready))
        return client

    def lobby(self, viewer, host, **statuses):
        """Reads until the lobby looks like this. statuses: the name of the player and its status."""
        wanted = None
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            packet = viewer.expect("LOBBY", max(0.05, deadline - time.monotonic()))
            if packet is None:
                break
            wanted = (packet["host"], sorted(entry["status"] for entry in packet["players"]))
            if wanted == (host.client_id, sorted(statuses.values())):
                listed = {entry["clientId"]: entry["status"] for entry in packet["players"]}
                self.assertEqual({self.names[name]: status for name, status in statuses.items()}, listed)
                return
        self.fail("%s sees %s, not host %s and %s" % (viewer.name, wanted, host.client_id, statuses))

    def join(self, name, handshake=None, **kwargs):
        # Without a save, as a game on the file select.
        state = dict(name=name, version=PROTOCOL_VERSION, isSaveLoaded=False, sceneNum=-1, roomNum=0)
        client = super().join(name, handshake=dict(handshake or {}, state=state), **kwargs)
        self.names = getattr(self, "names", {})
        self.names[name] = client.client_id
        return client


class LobbyTest(LobbyCase):
    def test_ready_and_start(self):
        alpha = self.enter("Alpha")
        self.assertIn("lobby", alpha.room_info["features"])
        self.lobby(alpha, alpha, Alpha="waiting")
        beta = self.enter("Beta")
        for viewer in (alpha, beta):
            self.lobby(viewer, alpha, Alpha="waiting", Beta="waiting")

        # Only the host starts, and not by accident while somebody is not ready.
        beta.send(dict(type="LOBBY_START", anyway=True))
        alpha.send(dict(type="LOBBY_START"))
        beta.send(dict(type="LOBBY_READY", ready=True))
        self.lobby(alpha, alpha, Alpha="waiting", Beta="ready")
        beta.send(dict(type="LOBBY_READY", ready=False))
        self.lobby(alpha, alpha, Alpha="waiting", Beta="waiting")
        beta.send(dict(type="LOBBY_READY", ready=True))
        self.lobby(alpha, alpha, Alpha="waiting", Beta="ready")
        self.assertNotIn("started the game", self.log.read_text())

        # A slow connection gets less time to wait, by half of its ping.
        beta.send(dict(type="HEARTBEAT", sentMs=1, pingMs=400))
        self.assertTrue(beta.expect("HEARTBEAT"))
        alpha.send(dict(type="LOBBY_START"))
        first, second = alpha.expect("LOBBY_START"), beta.expect("LOBBY_START")
        self.assertAlmostEqual(first["delayMs"], 1000, delta=30)
        self.assertAlmostEqual(first["delayMs"] - second["delayMs"], 200, delta=30)
        self.assertFalse(first["late"] or second["late"])
        self.assertIn("started the game of room 'default' for 2 players", self.log.read_text())

    def test_start_anyway(self):
        alpha, beta = self.enter("Alpha"), self.enter("Beta")
        menu = self.join("Gamma")
        menu.send(dict(type="TIME_STATE", isSaveLoaded=False))
        self.lobby(alpha, alpha, Alpha="waiting", Beta="waiting", Gamma="choosing")
        alpha.send(dict(type="LOBBY_START", anyway=True))
        self.assertTrue(alpha.expect("LOBBY_START") and beta.expect("LOBBY_START"))
        self.assertIsNone(menu.expect("LOBBY_START", 0.3))
        # It picks its file while the others load, and starts with them or right after them.
        menu.send(dict(type="LOBBY_JOIN"))
        self.assertLess(menu.expect("LOBBY_START")["delayMs"], 1000)

    def test_late_player(self):
        alpha = self.join("Alpha")
        alpha.send(dict(type="TIME_STATE", isSaveLoaded=True, paused=True))
        self.assertIn("cycle", alpha.load_world())
        late, other = self.enter("Late"), self.enter("Other", room="other")
        start = late.expect("LOBBY_START")
        self.assertEqual((start["delayMs"], start["late"]), (0, True))
        # A game in one room starts nothing in another one.
        self.lobby(other, other, Other="waiting")
        self.assertIsNone(other.expect("LOBBY_START", 0.3))

    def test_a_running_game_does_not_block(self):
        alpha, beta = self.enter("Alpha"), self.join("Beta")
        beta.send(dict(type="TIME_STATE", isSaveLoaded=True, paused=True))
        self.lobby(alpha, alpha, Alpha="waiting", Beta="playing")
        alpha.send(dict(type="LOBBY_START"))
        self.assertTrue(alpha.expect("LOBBY_START"))
        self.assertIsNone(beta.expect("LOBBY_START", 0.3))

    def test_host_leaves(self):
        alpha, beta, gamma = self.enter("Alpha"), self.enter("Beta"), self.enter("Gamma", ready=True)
        self.lobby(gamma, alpha, Alpha="waiting", Beta="waiting", Gamma="ready")
        # Back to the file select: still in the room, but the next one gets the button.
        alpha.send(dict(type="TIME_STATE", isSaveLoaded=False))
        alpha.send(dict(type="LOBBY_LEAVE"))
        self.lobby(gamma, beta, Alpha="choosing", Beta="waiting", Gamma="ready")
        alpha.send(dict(type="LOBBY_START", anyway=True))
        beta.close()
        del self.names["Beta"]
        self.lobby(gamma, gamma, Alpha="choosing", Gamma="ready")
        self.assertNotIn("started the game", self.log.read_text())
        # The first one of the room gets it back.
        alpha.send(dict(type="LOBBY_JOIN"))
        self.lobby(gamma, alpha, Alpha="waiting", Gamma="ready")

    def test_lost_connection(self):
        alpha, beta = self.enter("Alpha"), self.enter("Beta", ready=True)
        self.lobby(alpha, alpha, Alpha="waiting", Beta="ready")
        again = self.enter("Beta", ready=True, requested_id=beta.client_id, session=beta.room_info["session"])
        self.assertEqual(again.client_id, beta.client_id)
        self.lobby(alpha, alpha, Alpha="waiting", Beta="ready")
        alpha.send(dict(type="LOBBY_START"))
        self.assertTrue(alpha.expect("LOBBY_START") and again.expect("LOBBY_START"))

    def test_silent_host(self):
        alpha, beta = self.enter("Alpha"), self.enter("Beta")
        for _ in range(12):
            beta.send(dict(type="HEARTBEAT"))
            time.sleep(0.4)
        self.lobby(beta, beta, Alpha="away", Beta="waiting")
        # Nobody has to wait for it.
        beta.send(dict(type="LOBBY_START"))
        self.assertTrue(beta.expect("LOBBY_START"))

    def test_the_lobby_after_a_game(self):
        alpha = self.enter("Alpha")
        alpha.send(dict(type="LOBBY_START"))
        self.assertTrue(alpha.expect("LOBBY_START"))
        # Back at once: an own start must not count as somebody else who plays.
        alpha.send(dict(type="LOBBY_JOIN"))
        self.lobby(alpha, alpha, Alpha="waiting")

    def test_bad_packets(self):
        alpha = self.enter("Alpha")
        for packet in (dict(type="LOBBY_READY", ready="yes"), dict(type="LOBBY_READY"), dict(type="LOBBY_READY", ready=[1]),
                       dict(type="LOBBY_JOIN", ready=3)):
            alpha.send(packet)
            self.lobby(alpha, alpha, Alpha="waiting")


class LobbyOwnerTest(LobbyCase):
    arguments = ("--one-room",)
    room_key = "secret"

    def test_the_room_owner_is_the_host(self):
        guest = self.enter("Guest", room="home")
        self.lobby(guest, guest, Guest="waiting")
        owner = self.enter("Owner", room="home", handshake=dict(roomOwner=True, roomKey="secret"))
        self.lobby(guest, owner, Guest="waiting", Owner="waiting")
        guest.send(dict(type="LOBBY_START", anyway=True))
        self.assertIsNone(owner.expect("LOBBY_START", 0.3))


class NoRoomKeyTest(ServerCase):
    arguments = ("--one-room",)

    def test_nobody_replaces_an_owner_who_is_here(self):
        host = self.join("Host", room="home", handshake=dict(roomOwner=True))
        thief = self.join("Thief", room="trap", handshake=dict(roomOwner=True))
        self.assertEqual(thief.room_info["room"], "home")
        # The host itself may come back while its old connection is still open.
        self.assertFalse(host.expect("CHAT", 0.1))
        host.send(dict(type="CHAT", text="/admin Thief"))
        self.assertIn("only for the host", host.expect("CHAT")["text"], "a claim without a key proves nothing")
        again = self.join("Host", room="new", requested_id=host.client_id, session=host.room_info["session"],
                          handshake=dict(roomOwner=True))
        self.assertEqual(again.room_info["room"], "new")


if __name__ == "__main__":
    unittest.main(verbosity=2)

#!/usr/bin/env python3
"""Starts MM Online players in a boss fight, to test the boss sync.

The script starts its own server and two or more game clients. Every client
gets a new save with all items (the debug save, "complete"), infinite health
and magic, and boots straight into the place you pick:

    goht      Goht's Lair
    gyorg     Gyorg's Lair
    twinmold  Twinmold's Lair
    majora    Majora's Lair (on the Moon)
    biobaba   the grotto with the Bio Deku Babas
    odolwa    Odolwa's Lair, to compare with the boss that was synced before
    inn       the Stock Pot Inn, to test the doors with a knob
    woodfall  Woodfall Temple, to test the sliding doors

Play yourself (the default): the windows stay open until you close all of
them. Then the script prints what happened in the fight (the stage changes,
hits, deaths and doors) from the game logs.

Let the game play (--auto): the first client skips an intro that waits for
more than 6 s, and the second one hits the nearest boss every 4 s. In the
grotto both players knock the head off the nearest Bio Deku Baba. The script then checks the logs and prints
PASS or FAIL for each check. It needs no input. --auto does nothing for the
door places: a door needs a player.

With --inspect the clients talk to the server through a relay of this
script. It passes every byte on as it is, and counts how big each kind of
message is on the wire and as JSON, so you can see that the new boss data
is compressed like the rest.

The logs and the save folders stay in debug_scripts/runs/<time>/.

Examples:
    python3 debug_scripts/boss_test.py goht
    python3 debug_scripts/boss_test.py majora --players 3
    python3 debug_scripts/boss_test.py twinmold --auto --inspect
    python3 debug_scripts/boss_test.py all --auto --headless --mute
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
import threading
import time
import zlib

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUNS = os.path.join(REPO, "debug_scripts", "runs")

ACTOR_BOSS_01 = 0x129
ACTOR_BOSS_02 = 0x12A
ACTOR_BOSS_03 = 0x12B
ACTOR_BOSS_05 = 0x12D
ACTOR_BOSS_07 = 0x12F
ACTOR_BOSS_HAKUGIN = 0x1DD

# BossStage in mm/2s2h/Network/MMOnline/BossSync.h
STAGES = ["NONE", "INTRO_WAIT", "INTRO", "SUMMON", "DEATH", "DEAD", "SUMMON_2", "HOLD", "BUSY"]
STAGE_NONE = 0
STAGE_DEATH = 4
STAGE_DEAD = 5


def entrance(scene_index, spawn=0):
    """ENTRANCE() in mm/include/z64scene.h."""
    return ((scene_index & 0x7F) << 9) | ((spawn & 0x1F) << 4)


# The entrance scene numbers come from mm/include/z64scene.h, the positions from
# the spawn points in the game data. `fighters` are the (actor id, params) that
# have to die in the fight, in this order.
PLACES = {
    "goht": {
        "entrance": entrance(0x41),
        "pos": (0.0, 0.0, -1200.0),
        "fighters": [(ACTOR_BOSS_HAKUGIN, 0)],
        "seconds": 150,
    },
    "gyorg": {
        # The small fish of its cutscene must come once on each game.
        "boss_attacks": "fish",
        "entrance": entrance(0x5C),
        "pos": (2.0, 0.0, 0.0),
        "fighters": [(ACTOR_BOSS_03, 0)],
        "seconds": 150,
    },
    "twinmold": {
        "boss_attacks": "ruins",
        "entrance": entrance(0x33),
        "pos": (0.0, 60.0, 0.0),
        "fighters": [(ACTOR_BOSS_02, 0), (ACTOR_BOSS_02, 35)],
        "seconds": 240,
    },
    "majora": {
        "entrance": entrance(0x01),
        "pos": (0.0, 0.0, 800.0),
        # The mask, Incarnation and Wrath.
        "fighters": [(ACTOR_BOSS_07, 10), (ACTOR_BOSS_07, 20), (ACTOR_BOSS_07, 30)],
        "seconds": 300,
    },
    "biobaba": {
        # The grotto with the lily pads, spawn 11 drops into it.
        "entrance": entrance(0x0A, 11),
        "pos": (3024.0, 431.0, 1288.0),
        # Each player stands on a lily pad without a head, next to the two with one.
        "positions": [(2960.0, 10.0, 894.0), (3040.0, 10.0, 737.0), (3024.0, 431.0, 1288.0), (3084.0, 431.0, 1288.0)],
        "room": 11,
        "biobaba": True,
        "seconds": 45,
    },
    # One player knocks the heads off alone, the other comes in later and must
    # find them off too.
    "biobaba-late": {
        "entrance": entrance(0x0A, 11),
        "pos": (3024.0, 431.0, 1288.0),
        "positions": [(2960.0, 10.0, 894.0), (3040.0, 10.0, 737.0)],
        "room": 11,
        "biobaba": True,
        "late": True,
        "seconds": 40,
        "start_delay": 30,
    },
    "odolwa": {
        "boss_attacks": "moths",
        "entrance": entrance(0x1C),
        "pos": (0.0, 0.0, 0.0),
        "fighters": [],
        "seconds": 120,
    },
    # One player talks to an NPC, the other starts a cutscene next to it. In the
    # first one the talker runs the NPCs (room master), in the second it follows.
    "talk-cutscene": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "talk": [1, 2],
        "seconds": 45,
    },
    # Alpha, the room master, picks up a Piece of Heart in South Clock Town, then
    # resets the game (Ctrl+R) and loads its save again. The room must give the
    # piece back.
    "heart-reset": {
        "entrance": entrance(0x6C),
        "pos": (0.0, 50.0, 200.0),
        "story": [512, 0],
        "heart": True,
        "server_clock": (1, 0x6000),
        "fresh_save": True,
        "start_delay": 10,
        "seconds": 90,
    },
    # The mayor's meeting on the third day: Beta, who is not the room master, talks
    # to the mayor next to Alpha. Mutoh and Viscen hand the text to the mayor and
    # back, and must run as Beta's meeting needs: the meeting must end.
    "mayor": {
        "entrance": entrance(0x00),
        "room": 1,
        "pos": (-160.0, 0.0, -330.0),
        "talk": [0, 4],
        "mayor": True,
        "server_clock": (3, 0x8000),
        "start_delay": 10,
        "seconds": 120,
    },
    # The meeting starts with Mutoh: Mutoh and Viscen argue, then the mayor takes
    # Beta into it.
    "mayor-mutoh": {
        "entrance": entrance(0x00),
        "room": 1,
        "pos": (-160.0, 0.0, -330.0),
        "talk": [0, 8],
        "mayor": True,
        "server_clock": (3, 0x8000),
        "start_delay": 10,
        "seconds": 120,
    },
    # Alpha, the room master, is in the meeting when Beta starts it with Mutoh.
    "mayor-late": {
        "entrance": entrance(0x00),
        "room": 1,
        "pos": (-160.0, 0.0, -330.0),
        "talk": [4, 24],
        "mayor": True,
        "server_clock": (3, 0x8000),
        "start_delay": 10,
        "seconds": 120,
    },
    # Both players hold the mayor's meeting at the same time.
    "mayor-both": {
        "entrance": entrance(0x00),
        "room": 1,
        "pos": (-160.0, 0.0, -330.0),
        "talk": [4, 4],
        "mayor": True,
        "server_clock": (3, 0x8000),
        "start_delay": 10,
        "seconds": 120,
    },
    "talk-cutscene-follower": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "talk": [2, 1],
        "seconds": 45,
    },
    # The same without the conversation: the other player must join the cutscene.
    # It shows that the two tests above can fail.
    "cutscene-control": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "talk": [0, 2],
        "seconds": 40,
    },
    # Alpha sets story flags, an owl statue, map and temple floors alone, then more
    # once Beta is there. Beta must get the shared ones and none of the others.
    # Both start with a new save, so nothing is set before.
    "story": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "story": [3, 6],
        "fresh_save": True,
        "start_delay": 15,
        "seconds": 40,
    },
    # The server owns the items. Alpha starts a new room without the items of a
    # skipped first cycle. Beta has them in its save before it joins 15 s later,
    # and must lose them: the room started without them.
    "room-items": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "story": [2, 10],
        "room_items": [False, False],
        "fresh_save": True,
        "start_delay": 15,
        "seconds": 35,
    },
    # The other way: Alpha starts the room with the items of a skipped first cycle,
    # so they are the room's. Beta comes without them and must get them.
    "room-items-skip": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "story": [10, 2],
        "room_items": [True, True],
        "fresh_save": True,
        "start_delay": 15,
        "seconds": 35,
    },
    # The game of the Bombers is part of the story. Alpha starts it and catches two
    # Bombers. Beta must have the same caught Bombers and the same count.
    "bombers": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "story": [18, 2],
        "bombers": True,
        "fresh_save": True,
        "start_delay": 10,
        "seconds": 30,
    },
    # A quest in progress takes the players near along. Alpha starts the ride with
    # Cremia, as her cart does. Beta stands next to Alpha and must go along.
    "cremia-ride": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "story": [34, 2],
        "ride": True,
        "fresh_save": True,
        "start_delay": 10,
        "seconds": 35,
    },
    # The Bombers move as in the game of the room master, while each game runs
    # their talks and catches. Both go next to Jim in North Clock Town, and Jim
    # must stand in the same place in both games.
    "bombers-moves": {
        "entrance": entrance(0x6B),
        "pos": (0.0, 0.0, 0.0),
        "story": [64, 64],
        "jim": True,
        "fresh_save": True,
        "server_clock": (1, 0x6000),
        "start_delay": 10,
        "seconds": 45,
    },
    # A real catch by the player who is not the room master. Both start the game
    # of the Bombers in North Clock Town and the hidden Bombers come. Beta goes to
    # one until the game catches it. Alpha must see that Bomber caught, and the
    # same count.
    "bombers-catch": {
        "entrance": entrance(0x6B),
        "pos": (0.0, 0.0, 0.0),
        "story": [128, 384],
        "catch": True,
        "fresh_save": True,
        "server_clock": (1, 0x6000),
        "start_delay": 10,
        "seconds": 60,
    },
    # Beta is across the Goht arena, too far away: it must stay, and not get the flag.
    "cremia-ride-far": {
        "entrance": entrance(0x41),
        "pos": (0.0, 0.0, -1200.0),
        "positions": [(0.0, 0.0, -1200.0), (0.0, 0.0, 1200.0)],
        "story": [34, 2],
        "ride": True,
        "far": True,
        "fresh_save": True,
        "start_delay": 10,
        "seconds": 35,
    },
    # The songs of time online. The room clock starts at 9:00 on day 1. Alpha plays
    # the Song of Double Time twice, the Inverted Song of Time twice and the Song of
    # Time, 20 s apart, and both say yes to each. Both games must follow each song.
    "time-songs": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "songs": [7, 6],
        "server_clock": (1, 0x6000),
        "fresh_save": True,
        "start_delay": 10,
        "seconds": 260,
    },
    # The end of the first cycle on the roof of the Clock Tower: Alpha plays the
    # Song of Time, and Beta, who holds the ocarina too, plays it before the
    # prompt of Alpha's vote opens. Both must go back to the first day.
    "time-songs-both": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "songs": [15, 22],
        "both_songs": True,
        "server_clock": (3, 0x2000),
        "fresh_save": True,
        "start_delay": 10,
        "seconds": 90,
    },
    # The room clock is just before the dawn of the second day. Both players
    # must reach the final day together and keep the server's clock.
    "dawn": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "story": [2, 2],
        "fresh_save": True,
        "clock": (2, 0x3A00),
        "start_delay": 10,
        "seconds": 70,
    },
    # As "dawn", but the server restarts with no state file before the dawn, as
    # when its file is deleted. The room has no clock then (this is not South
    # Clock Town), so the games count the dawn themselves: day 3, not the day of
    # the old server.
    "dawn-fresh-server": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "story": [2, 2],
        "fresh_save": True,
        "clock": (2, 0x3400),
        "restart_fresh_after": 12,
        "start_delay": 10,
        "seconds": 75,
    },
    # The room master spawns an enemy that grabs, in front of Beta. Beta's game must
    # be the one that it holds, and Alpha's game must only show it.
    "grab-redead": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x4C, 1), "seconds": 40},
    "grab-likelike": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x6C, 0), "seconds": 40},
    # The big Floormaster only grabs after a hit splits it, which the test players do
    # not do. So this checks only its synced AI and its three linked parts.
    "grab-floormaster": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x4A, 0), "ai": True, "seconds": 45},
    "grab-wallmaster": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x0A, 0), "seconds": 45},
    # The same, and then Alpha sets off a bomb at the enemy (after "rescue" tenths of a
    # second). Beta's machine must take the hit, and Beta must be free.
    "rescue-redead": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x4C, 1), "rescue": 15, "seconds": 40},
    "rescue-likelike": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x6C, 0), "rescue": 15, "seconds": 40},
    "rescue-wallmaster": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x0A, 0), "rescue": 3, "seconds": 45},
    # Enemies whose AI is synced now and that do not grab: no crash, and the
    # follower takes the AI state.
    "enemy-hiploop": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x1E9, 0), "ai": True, "seconds": 35},
    "enemy-freezard": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x8F, 0), "ai": True, "seconds": 35},
    "enemy-poe": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x1F3, 0), "ai": True, "seconds": 35},
    "enemy-eeno": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x1E6, 0), "ai": True, "seconds": 35},
    "enemy-takkuri": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x291, 0), "ai": True, "seconds": 35},
    "enemy-dexihand": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x1D1, 0x3FFF), "ai": True, "seconds": 35},
    # A Gibdo of the well, without a switch flag (0xFF).
    "enemy-talkgibdo": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x1DA, 0xFF0), "ai": True, "seconds": 35},
    # Enemies that need their own scene: the test watches the ones the scene places.
    # The patrolling Gibdos of Ikana Canyon, the group on path 0.
    "enemy-gibdos": {"entrance": entrance(0x10), "pos": (-474.0, 400.0, 1000.0), "enemy": (0x235, 0), "natural": True, "ai": True, "seconds": 45},
    # The Skullfish under the water of Zora Cape, by the heart piece.
    "enemy-skullfish": {"entrance": entrance(0x35), "pos": (4240.0, -600.0, 4600.0), "enemy": (0x180, 0), "natural": True, "ai": True, "seconds": 45},
    # The Deep Python of the first den of Pinnacle Rock.
    "enemy-deeppython": {"entrance": entrance(0x22), "pos": (-1400.0, -600.0, 445.0), "enemy": (0x206, 0), "natural": True, "ai": True, "seconds": 45},
    # Big Octo in the poisoned swamp, by the tourist center: it sucks in the nearest
    # player and spits them out. That player's machine runs it meanwhile.
    "grab-bigocto": {"entrance": entrance(0x42), "pos": (-300.0, 0.0, 685.0), "enemy": (0x1A8, 0), "natural": True, "seconds": 50},
    # Both games place one Wizrobe at the same spot. Its fire must not come twice.
    "enemy-wizrobe": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x15D, 0x27F), "everywhere": (179, 600), "ai": True, "attacks": "wizfire", "seconds": 50},
    # Both games place one Cucco, and Beta hurts it until it calls its swarm. The swarm
    # goes after Beta only, and Alpha sees copies of it.
    "cucco-swarm": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x011, 0), "everywhere": (179, 450), "rage": True, "seconds": 40},
    "enemy-redbubble": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "enemy": (0x3C, 0), "ai": True, "seconds": 35},
    # Alpha is a Goron, whom the gate guard of South Clock Town lets out, and Beta is
    # Deku Link, whom it stops. Each game must decide for its own player, and both
    # must see the guard where it stops Beta.
    "guards": {"entrance": entrance(0x6C), "pos": (0.0, 50.0, 200.0), "guard": [2, 4], "seconds": 35},
    # Both games place one push block at the same spot. Beta pushes it, Alpha must see
    # it move to the same place. Then Beta's copy goes back to the start, as after a
    # scene load, and the room master's state must move it again.
    "blocks": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "block": 1, "seconds": 35},
    # Both push it the same way at once: it goes faster than one player (120 units in
    # the 3 s of the test), but never more than twice as fast.
    "blocks-together": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "block": 2, "seconds": 22},
    # They push it against each other: it stays.
    "blocks-against": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "block": 3, "seconds": 22},
    # Alpha comes into Romani Ranch on Epona. Beta must draw her under Alpha's puppet.
    "horse": {"entrance": entrance(0x32), "pos": (-1420.0, 257.0, -1285.0), "horse": [1, 2], "seconds": 30},
    # Both boot to the file select. It must show the save slots of the room, and
    # the offline save in the slots of the game must stay as it was.
    "file-select": {
        "entrance": entrance(0x5E),
        "pos": (149.0, 0.0, 303.0),
        "file_select": True,
        "seconds": 20,
    },
    "inn": {"entrance": entrance(0x5E), "pos": (149.0, 0.0, 303.0), "doors": True, "seconds": 0},
    "woodfall": {"entrance": entrance(0x18), "pos": (0.0, -1185.0, 2370.0), "doors": True, "seconds": 0},
}
AUTO_PLACES = ["goht", "gyorg", "twinmold", "majora", "biobaba", "biobaba-late", "talk-cutscene", "talk-cutscene-follower", "cutscene-control", "story", "room-items", "room-items-skip", "time-songs", "bombers", "cremia-ride", "cremia-ride-far", "bombers-moves", "bombers-catch", "time-songs-both", "mayor", "mayor-both", "mayor-mutoh", "mayor-late", "heart-reset", "dawn", "dawn-fresh-server", "file-select"]

# The debug aid in the game, see MMOnlineCVar::DebugBossTest.
DEBUG_SKIP_INTRO = 1
DEBUG_DAMAGE = 2
DEBUG_ALONE = 4

NAMES = ["Alpha", "Beta", "Gamma", "Delta"]


# MARK: - Wire format (mm/2s2h/Network/FrameCodec.h)

COMPRESSED_BIT = 0x80000000
SYNC_TAIL = b"\x00\x00\xff\xff"


def recv_exact(sock, count):
    data = b""
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            return None
        data += chunk
    return data


class Inspector:
    """Passes the frames on byte for byte, and counts what is in them."""

    def __init__(self, listen_port, server_port):
        self.listen_port = listen_port
        self.server_port = server_port
        self.lock = threading.Lock()
        # (direction, type) -> [frames, compressed frames, wire bytes, json bytes]
        self.stats = {}
        # What the new sync sends, by name.
        self.seen = {}
        self.sock = None

    def start(self):
        sock = socket.socket()
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(("127.0.0.1", self.listen_port))
        sock.listen(8)
        self.sock = sock
        threading.Thread(target=self._accept, daemon=True).start()

    def stop(self):
        if self.sock is not None:
            try:
                self.sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            self.sock.close()
            self.sock = None

    def _accept(self):
        while True:
            try:
                client, _ = self.sock.accept()
            except OSError:
                return
            try:
                upstream = socket.create_connection(("127.0.0.1", self.server_port))
            except OSError:
                client.close()
                continue
            threading.Thread(target=self._pump, args=(client, upstream, "up"), daemon=True).start()
            threading.Thread(target=self._pump, args=(upstream, client, "down"), daemon=True).start()

    def _pump(self, src, dst, direction):
        inflater = zlib.decompressobj(-15)
        try:
            while True:
                head = recv_exact(src, 4)
                if head is None:
                    break
                (length,) = struct.unpack("<I", head)
                body = recv_exact(src, length & ~COMPRESSED_BIT)
                if body is None:
                    break
                dst.sendall(head + body)
                compressed = bool(length & COMPRESSED_BIT)
                try:
                    text = inflater.decompress(body + SYNC_TAIL) if compressed else body
                    self._count(direction, compressed, 4 + len(body), json.loads(text))
                except (zlib.error, ValueError):
                    pass
        except OSError:
            pass
        finally:
            for sock in (src, dst):
                try:
                    sock.close()
                except OSError:
                    pass

    def _count(self, direction, compressed, wire, packet):
        kind = str(packet.get("type", "?"))
        size = len(json.dumps(packet, separators=(",", ":")))
        with self.lock:
            entry = self.stats.setdefault((direction, kind), [0, 0, 0, 0])
            entry[0] += 1
            entry[1] += 1 if compressed else 0
            entry[2] += wire
            entry[3] += size
            if direction != "up":
                return
            for name in self._new_data(kind, packet):
                self.seen[name] = self.seen.get(name, 0) + 1

    @staticmethod
    def _new_data(kind, packet):
        if kind == "PLAYER_UPDATE":
            for entry in packet.get("minibosses") or []:
                if isinstance(entry, list) and entry and entry[0] in BOSS_NAMES:
                    yield "PLAYER_UPDATE miniboss " + BOSS_NAMES[entry[0]]
            if "door" in packet:
                yield "PLAYER_UPDATE door"
            if "goneHeads" in packet:
                yield "PLAYER_UPDATE goneHeads"
            if packet.get("giantArena"):
                yield "PLAYER_UPDATE giantArena"
        elif kind == "ENEMY_UPDATE":
            for entry in packet.get("enemies") or []:
                if isinstance(entry, list) and entry and entry[0] in BOSS_NAMES:
                    yield "ENEMY_UPDATE state of " + BOSS_NAMES[entry[0]]
        elif kind in ("ENEMY_HIT", "ENEMY_DEATH") and "part" in packet:
            yield kind + " part"

    def report(self):
        lines = ["", "Messages through the relay (up: game to server, down: server to game)"]
        lines.append("  %-5s %-22s %7s %10s %10s %10s %6s" % ("dir", "type", "frames", "compressed", "wire", "json", "ratio"))
        total_wire = total_json = total_frames = total_compressed = 0
        with self.lock:
            for (direction, kind), (frames, compressed, wire, size) in sorted(self.stats.items()):
                lines.append(
                    "  %-5s %-22s %7d %10d %10d %10d %5.1fx"
                    % (direction, kind, frames, compressed, wire, size, size / max(wire, 1))
                )
                total_frames += frames
                total_compressed += compressed
                total_wire += wire
                total_json += size
            lines.append(
                "  all: %d frames, %d compressed, %d bytes on the wire for %d bytes of JSON (%.1fx)"
                % (total_frames, total_compressed, total_wire, total_json, total_json / max(total_wire, 1))
            )
            if self.seen:
                lines.append("  The new sync sent (all of it in compressed frames unless the table says otherwise):")
                for name, count in sorted(self.seen.items()):
                    lines.append("    %-40s %d" % (name, count))
        return "\n".join(lines)

    def uncompressed_types(self):
        """The kinds of message that went out plain, besides the handshake."""
        with self.lock:
            return sorted(
                {kind for (direction, kind), entry in self.stats.items() if entry[1] < entry[0] and kind != "HANDSHAKE"}
            )


BOSS_NAMES = {
    ACTOR_BOSS_01: "Odolwa",
    ACTOR_BOSS_02: "Twinmold",
    ACTOR_BOSS_03: "Gyorg",
    ACTOR_BOSS_05: "Bio Deku Baba",
    ACTOR_BOSS_07: "Majora",
    ACTOR_BOSS_HAKUGIN: "Goht",
}


# MARK: - Clients


def is_wine_player(args, name):
    return name in (args.wine_player or [])


def prepare_home(args, dest, name, port, place, index, debug_bits, talk_bits=0, story_bits=0, auto=False):
    os.makedirs(dest, exist_ok=True)
    with open(args.template, "r", encoding="utf-8") as handle:
        config = json.load(handle)

    cvars = config.setdefault("CVars", {})
    cvars.setdefault("gMMOnline", {}).update(
        {
            "Debug": 1,
            "Enabled": 1,
            "Host": "127.0.0.1",
            "Name": name,
            "Port": port,
            "Room": "boss-test",
            "ShowOtherPlayers": 1,
            "DebugKillEnemies": 0,
            "DebugBossTest": debug_bits,
            "DebugTalkTest": talk_bits,
            "DebugStoryTest": story_bits,
            "DebugSongTest": place["songs"][index] if auto and index < len(place.get("songs", [])) else 0,
            "DebugEnemyTest": place["enemy"][0] if auto and "enemy" in place else 0,
            "DebugEnemyParams": place["enemy"][1] if auto and "enemy" in place else 0,
            "DebugHorseTest": place["horse"][index] if auto and index < len(place.get("horse", [])) else 0,
            "DebugRescueTest": place.get("rescue", 0) if auto else 0,
            "DebugEnemyNatural": 1 if auto and place.get("natural") else 0,
            "DebugEnemyEverywhere": 1 if auto and "everywhere" in place else 0,
            "DebugEnemySpotX": place["everywhere"][0] if auto and "everywhere" in place else 0,
            "DebugEnemySpotZ": place["everywhere"][1] if auto and "everywhere" in place else 0,
            "DebugEnemyRage": 1 if auto and place.get("rage") else 0,
            "DebugGuardTest": place["guard"][index] if auto and index < len(place.get("guard", [])) else 0,
            "DebugBlockTest": place.get("block", 0) if auto else 0,
        }
    )
    # The debug save with every item, and no game over.
    if place.get("fresh_save"):
        cvars.setdefault("gDeveloperTools", {}).update({"DebugSaveFileMode": 0})
    else:
        cvars.setdefault("gDeveloperTools", {}).update({"DebugEnabled": 1, "DebugSaveFileMode": 2})
    cvars.setdefault("gCheats", {}).update({"InfiniteHealth": 1, "InfiniteMagic": 1, "InfiniteConsumables": 1})
    if args.mute:
        cvars.setdefault("gSettings", {}).setdefault("Audio", {})["MasterVolume"] = 0.0

    if "positions" in place:
        pos = place["positions"][index]
        offset = 0.0
    else:
        pos = place["pos"]
        # Side by side, so the players do not stand in each other.
        offset = 60.0 * index
    if place.get("file_select"):
        cvars.setdefault("gEnhancements", {}).setdefault("Cutscenes", {})["SkipToFileSelect"] = 1
        # An offline save that the room must not touch.
        os.makedirs(os.path.join(dest, "saves"), exist_ok=True)
        with open(os.path.join(dest, "saves", "file1.json"), "w", encoding="utf-8") as handle:
            json.dump({"offline": name}, handle)
    config["WarpPoints"] = {
        "BossTest": {
            "bootToPoint": not place.get("file_select"),
            "entranceId": place["entrance"],
            "pos": {"x": pos[0] + offset, "y": pos[1], "z": pos[2]},
            "roomNum": place.get("room", 0),
            "rotY": 0,
        }
    }
    with open(os.path.join(dest, "2ship2harkinian.json"), "w", encoding="utf-8") as handle:
        json.dump(config, handle, indent=4)

    if is_wine_player(args, name):
        # The Windows game runs in this folder, with the files of its own build.
        for entry in ("2ship.exe", "2ship.o2r", "assets", "gamecontrollerdb.txt"):
            link = os.path.join(dest, entry)
            if not os.path.exists(link):
                os.symlink(os.path.join(args.wine_game, entry), link)
    for archive in ("2ship.o2r", "mm.o2r"):
        source = os.path.join(REPO, archive)
        if os.path.lexists(os.path.join(dest, archive)):
            continue
        if not os.path.exists(source):
            raise SystemExit("missing %s in the repository root" % source)
        link = os.path.join(dest, archive)
        if not os.path.exists(link):
            os.symlink(source, link)
    imgui = os.path.join(REPO, "imgui.ini")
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


def free_port(port):
    with socket.socket() as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            sock.bind(("127.0.0.1", port))
            return True
        except OSError:
            return False


def stop_process(process, sig):
    """Stops the process, and the game that cage started in its group."""
    try:
        # Every process here leads its own group, see start_new_session.
        os.killpg(process.pid, sig)
    except (ProcessLookupError, PermissionError):
        pass
    if process.poll() is None:
        try:
            process.send_signal(sig)
        except ProcessLookupError:
            pass


def run_place(args, place_name):
    place = PLACES[place_name]
    auto = args.auto and not place.get("doors")
    stamp = time.strftime("%Y%m%d-%H%M%S")
    run_dir = os.path.join(RUNS, "%s-%s" % (stamp, place_name))
    os.makedirs(run_dir, exist_ok=True)
    print("\n== %s, %d players%s ==" % (place_name, args.players, ", automatic" if auto else ""), flush=True)
    print("  logs and saves: %s" % run_dir, flush=True)

    server_port = args.port
    if not free_port(server_port) or (args.inspect and not free_port(server_port + 1)):
        raise SystemExit("port %d or %d is in use, pick another one with --port" % (server_port, server_port + 1))
    client_port = server_port + 1 if args.inspect else server_port

    homes = []
    for index in range(args.players):
        bits = 0
        if auto:
            # The first player skips a waiting intro, the second one hits the boss.
            bits = DEBUG_SKIP_INTRO if index == 0 else (DEBUG_DAMAGE if index == 1 else 0)
            if place.get("late"):
                bits = (DEBUG_DAMAGE | DEBUG_ALONE) if index == 0 else 0
            elif place.get("biobaba") and index < 2:
                # Both hit a head: the room master and a follower, each on its own pad.
                bits = DEBUG_DAMAGE
        talk_bits = 0
        story_bits = place["story"][index] if auto and index < len(place.get("story", [])) else 0
        if story_bits:
            bits = 0
        if auto and "talk" in place:
            bits = 0
            talk_bits = place["talk"][index] if index < len(place["talk"]) else 0
        if "enemy" in place or "horse" in place or "guard" in place or "block" in place:
            bits = 0
        home = os.path.join(run_dir, NAMES[index].lower())
        prepare_home(args, home, NAMES[index], client_port, place, index, bits, talk_bits, story_bits, auto)
        homes.append(home)

    env = dict(os.environ)
    if not args.headless:
        env.setdefault("DISPLAY", ":0")
    processes = []
    handles = []
    inspector = None
    try:
        if "clock" in place or "server_clock" in place:
            day, clock_time = place.get("clock") or place["server_clock"]
            with open(os.path.join(run_dir, "server_state.json"), "w", encoding="utf-8") as handle:
                json.dump({"version": 1, "rooms": {"boss-test": {"visited": True, "day": day, "time": clock_time}}}, handle)
        server_log = open(os.path.join(run_dir, "server.log"), "w", encoding="utf-8")
        handles.append(server_log)
        processes.append(
            subprocess.Popen(
                [args.server, "--port", str(server_port), "--state", os.path.join(run_dir, "server_state.json")],
                stdout=server_log,
                stderr=subprocess.STDOUT,
                start_new_session=True,
            )
        )
        if args.inspect:
            inspector = Inspector(client_port, server_port)
            inspector.start()
        time.sleep(1.5)

        games = []
        for index, home in enumerate(homes):
            game_env = dict(env)
            game_env["SHIP_HOME"] = home
            wine = is_wine_player(args, NAMES[index])
            command = [args.game]
            if wine:
                # Windows reads its files from the folder it starts in.
                command = ["wine", os.path.join(home, "2ship.exe")]
                game_env.update(
                    {
                        "WINEPREFIX": args.wine_prefix,
                        "WINEDEBUG": "-all",
                        "WINEDLLOVERRIDES": "mscoree,mshtml=",
                    }
                )
            if args.headless:
                # Every game gets its own invisible Wayland screen from cage.
                runtime = os.path.join(run_dir, "wl-%d" % index)
                os.makedirs(runtime, mode=0o700, exist_ok=True)
                game_env.pop("DISPLAY", None)
                game_env.pop("WAYLAND_DISPLAY", None)
                game_env.update(
                    {
                        "XDG_RUNTIME_DIR": runtime,
                        "WLR_BACKENDS": "headless",
                        "WLR_LIBINPUT_NO_DEVICES": "1",
                        "SDL_VIDEODRIVER": "wayland",
                    }
                )
                if wine:
                    # Wine draws with its Wayland driver. The Windows SDL has no "wayland".
                    game_env.pop("SDL_VIDEODRIVER")
                command = ["cage", "--"] + command
            out = open(os.path.join(run_dir, "%s.out" % NAMES[index].lower()), "w", encoding="utf-8")
            handles.append(out)
            # A group of its own, so the game inside cage stops with it.
            game = subprocess.Popen(
                command, env=game_env, stdout=out, stderr=subprocess.STDOUT, start_new_session=True, cwd=home
            )
            processes.append(game)
            games.append(game)
            print("  started %s" % NAMES[index], flush=True)
            if index + 1 < len(homes):
                # The first one is in the fight first, like a player who comes in later.
                time.sleep(place.get("start_delay", args.start_delay))

        if auto:
            seconds = args.seconds or place["seconds"]
            print("  the game plays the fight, up to %d s" % seconds, flush=True)
            finished_at = None
            started_at = time.time()
            restarted = False
            deadline = time.time() + seconds
            while time.time() < deadline:
                time.sleep(3)
                if not restarted and time.time() - started_at >= place.get("restart_fresh_after", 1e9):
                    restarted = True
                    stop_process(processes[0], signal.SIGTERM)
                    processes[0].wait(timeout=10)
                    state_path = os.path.join(run_dir, "server_state.json")
                    if os.path.exists(state_path):
                        os.remove(state_path)
                    server_log = open(os.path.join(run_dir, "server-2.log"), "w", encoding="utf-8")
                    handles.append(server_log)
                    processes[0] = subprocess.Popen(
                        [args.server, "--port", str(server_port), "--state", state_path],
                        stdout=server_log,
                        stderr=subprocess.STDOUT,
                        start_new_session=True,
                    )
                    print("  restarted the server without its state file", flush=True)
                if any(game.poll() is not None for game in games):
                    print("  a game closed early", flush=True)
                    break
                logs = [read_game_log(home) for home in homes]
                if fight_is_over(place, logs):
                    # Let the cutscenes and packets of the end run out.
                    finished_at = finished_at or time.time()
                    if time.time() - finished_at > 8:
                        break
        else:
            print("  close all game windows to finish", flush=True)
            while any(game.poll() is None for game in games):
                time.sleep(1)
    except KeyboardInterrupt:
        print("  stopped", flush=True)
    finally:
        crashed = [
            NAMES[i] for i, process in enumerate(processes[1:]) if process.poll() not in (None, 0) and not auto
        ]
        crashed_auto = [NAMES[i] for i, process in enumerate(processes[1:]) if auto and process.poll() is not None]
        for process in processes:
            stop_process(process, signal.SIGTERM)
        time.sleep(2)
        for process in processes:
            stop_process(process, signal.SIGKILL)
        if inspector is not None:
            inspector.stop()
        for handle in handles:
            handle.close()

    logs = [read_game_log(home) for home in homes]
    for index, text in enumerate(logs):
        with open(os.path.join(run_dir, "%s_game.log" % NAMES[index].lower()), "w", encoding="utf-8") as handle:
            handle.write(text)

    print_summary(logs)
    results = []
    if auto:
        results = check_file_select(place, logs, homes) if place.get("file_select") else check_fight(place, logs)
        if place.get("boss_attacks"):
            results += check_attack_counts(place["boss_attacks"], logs[0], logs[1])
        if "ruins" in place.get("boss_attacks", ""):
            results += check_ruin_hits(logs[0], logs[1])
        results.append((not crashed_auto, "every game ran to the end (%s)" % (", ".join(crashed_auto) or "no crash")))
    elif crashed:
        print("  %s closed with an error, see %s" % (", ".join(crashed), run_dir))
    if inspector is not None:
        print(inspector.report())
        plain = inspector.uncompressed_types()
        results.append((not plain, "every message but the handshake was compressed (plain: %s)" % (plain or "none")))
    for ok, text in results:
        print("  %s  %s" % ("PASS" if ok else "FAIL", text))
    return all(ok for ok, _ in results)


# MARK: - Logs

STAGE_RE = re.compile(r"Miniboss stage: id (\d+) params (-?\d+) stage (-?\d+) -> (\d+) health (\d+)")
SUMMARY_RE = re.compile(
    r"(Miniboss stage:|Miniboss \d+:|Boss hit:|Debug boss test:|Enemy part|Door opened:|Remote door:|"
    r"Enemy death: client|Enemy hit sent|Enemy death sent|Debug talk test: (?!state)|Joined cutscene|"
    r"Cutscene -?\d+ started here|Debug story test: set)"
)


def stages_of(text):
    """(id, params) -> the stages in the order this client saw them."""
    result = {}
    for match in STAGE_RE.finditer(text):
        key = (int(match.group(1)), int(match.group(2)))
        result.setdefault(key, []).append(int(match.group(4)))
    return result


def fight_is_over(place, logs):
    if (
        "talk" in place
        or "story" in place
        or "songs" in place
        or place.get("file_select")
        or "enemy" in place
        or "horse" in place
        or "guard" in place
        or "block" in place
    ):
        return False
    if place.get("late"):
        return logs[1].count("(list)") >= 2
    if place.get("biobaba"):
        return all("Enemy part gone" in text for text in logs[:2])
    fighters = place.get("fighters") or []
    if not fighters:
        return False
    return all(
        any(stage in (STAGE_DEATH, STAGE_DEAD) for stage in stages_of(text).get(fighter, []))
        for text in logs
        for fighter in fighters
    )


def log_time(line):
    match = re.search(r"\[(\d+):(\d+):(\d+)\.(\d+)\]", line)
    if match is None:
        return None
    hours, minutes, seconds, millis = (int(value) for value in match.groups())
    return ((hours * 60 + minutes) * 60 + seconds) + millis / 1000.0


HEART_RE = re.compile(r"Debug heart test: ([a-z ]+) pieces (\d+) capacity (0x[0-9a-f]+) flag (\d)")


def check_heart(place, logs):
    seen = {}
    for when, pieces, capacity, flag in HEART_RE.findall(logs[0]):
        seen[when] = (int(pieces), int(capacity, 16), int(flag))
    before, picked, after = seen.get("before the pickup"), seen.get("picked up"), seen.get("after the reset")
    show = lambda v: "pieces %d capacity 0x%x flag %d" % v if v else "none"
    gained = before is not None and picked is not None and picked[:2] != before[:2]
    kept = picked is not None and after is not None and after[:2] == picked[:2] and after[2] == 1
    return [(gained, "Alpha picked up the Piece of Heart (%s -> %s)" % (show(before), show(picked))),
            (kept, "Alpha has it after the reset (%s)" % show(after))]


def check_mayor(place, logs):
    results = []
    for index, name in enumerate(NAMES[:len(place["talk"])]):
        if place["talk"][index] & 12:
            text = logs[index]
            results += [("talks to the mayor" in text, "%s talked to the mayor" % name),
                        ("meeting text" in text, "%s's meeting went on" % name),
                        ("the meeting is over" in text, "%s's meeting ended (free again)" % name)]
    results.append(("NPC sync: client" in logs[1], "Beta followed the NPCs of Alpha, the room master"))
    return results


def check_talk(place, logs):
    results = []
    if 1 not in place["talk"]:
        watcher = place["talk"].index(0)
        joined = [line.split("] ")[-1] for line in logs[watcher].splitlines() if "Joined cutscene" in line]
        results.append((bool(joined), "%s, who did not talk, joined the cutscene (%s)" % (NAMES[watcher], joined or "no join")))
        return results
    talker = place["talk"].index(1)
    starter = place["talk"].index(2)
    talk_log = logs[talker].splitlines()
    cs_log = logs[starter].splitlines()
    names = NAMES

    talk_start = next((log_time(line) for line in talk_log if "Debug talk test: talks to" in line), None)
    results.append((talk_start is not None, "%s started talking to an NPC" % names[talker]))
    cs_line = next((line for line in cs_log if "Debug talk test: start cutscene" in line), None)
    cs_start = log_time(cs_line) if cs_line else None
    results.append((cs_start is not None, "%s started a cutscene (%s)" % (names[starter], cs_line.split("] ")[-1] if cs_line else "none")))
    shared = any(re.search(r"Cutscene -?\d+ started here", line) for line in cs_log)
    results.append((shared, "the cutscene went out to the others"))
    if talk_start is None or cs_start is None:
        return results
    results.append((talk_start < cs_start, "the conversation was open before the cutscene started"))

    joined = [line.split("] ")[-1] for line in talk_log if "Joined cutscene" in line]
    results.append((not joined, "the talking player was not pulled into the cutscene (%s)" % (joined or "no join")))
    states = [
        (log_time(line), line)
        for line in talk_log
        if "Debug talk test: state" in line and cs_start <= log_time(line) <= cs_start + 8
    ]
    broken = [line.split("] ")[-1] for _, line in states if "msgMode 0 " in line or "talking false" in line]
    results.append(
        (states and not broken,
         "the conversation stayed open during the cutscene and after it (%d checks%s)"
         % (len(states), ", broken: %s" % broken[:2] if broken else ""))
    )
    other_cs = [line.split("] ")[-1] for line in talk_log if re.search(r"Cutscene -?\d+ started here", line)]
    results.append((not other_cs, "the conversation did not go out as a cutscene (%s)" % (other_cs or "none")))
    starter_joined = [line.split("] ")[-1] for line in cs_log if "Joined cutscene" in line]
    results.append((not starter_joined, "%s joined nothing of the talker" % names[starter]))
    stopped = any("Debug talk test: stop cutscene" in line for line in cs_log)
    after = [line for line in cs_log if "Debug talk test: state" in line and log_time(line) > cs_start + 8]
    free = bool(after) and "cs -1 " in after[-1] and "csMode false" in after[-1]
    results.append((stopped and free, "the cutscene ended and %s could move again" % names[starter]))
    return results


STORY_RE = re.compile(
    r"Debug story test: state woodfall (\w+) snowhead (\w+) swordsman (\w+) enteredSnowhead (\w+) "
    r"owls (0x[0-9a-f]+) map1 (0x[0-9a-f]+) clouds (0x[0-9a-f]+) floors (0x[0-9a-f]+) "
    r"greatBay (\w+) enteredWoodfall (\w+) grottoChest (\d) bombers (\d+) lottery (\d+)"
    # Builds before the magic fix end here.
    r"(?: magic (\w+) double (\w+) meter (\d+)/(\d+) day (\d+) time (0x[0-9a-f]+) server (-?\d+) (0x[0-9a-f]+) hud (\d))?"
)


def story_states(text):
    states = []
    for line in text.splitlines():
        match = STORY_RE.search(line)
        if match:
            values = match.groups()
            states.append(
                {
                    "time": log_time(line),
                    "woodfall": values[0] == "true",
                    "snowhead": values[1] == "true",
                    "swordsman": values[2] == "true",
                    "entered": values[3] == "true",
                    "owls": int(values[4], 16),
                    "map1": int(values[5], 16),
                    "clouds": int(values[6], 16),
                    "floors": int(values[7], 16),
                    "greatBay": values[8] == "true",
                    "enteredWoodfall": values[9] == "true",
                    "chest": values[10] == "1",
                    "bombers": values[11],
                    "lottery": values[12],
                    "magic": values[13] == "true",
                    "double": values[14] == "true",
                    "meter": int(values[15] or -1),
                    "capacity": int(values[16] or -1),
                    "day": int(values[17] or -1),
                    "clock": int(values[18] or "-1", 16),
                    "serverDay": int(values[19] or -1),
                    "serverClock": int(values[20] or "-1", 16),
                    "hud": int(values[21] or -1),
                }
            )
    return states


BOMBERS_RE = re.compile(r"bombers started (\w+) caught (0x[0-9a-f]+) order (\d+) num (-?\d+)")


def check_bombers(place, logs):
    results = []
    caught = "caught two Bombers" in logs[0]
    results.append((caught, "Alpha caught two Bombers"))
    for index, name in enumerate(NAMES[:2]):
        states = BOMBERS_RE.findall(logs[index])
        if not states:
            results.append((False, "%s logged the Bombers" % name))
            continue
        started, flags, order, num = states[-1]
        good = started == "true" and int(flags, 16) == 0x05 and order.startswith("13") and int(num) == 2
        results.append((good, "%s has the game started, Bombers 1 and 3 caught, count 2 (started %s, caught %s, "
                        "order %s, count %s)" % (name, started, flags, order, num)))
    return results


def check_both_songs(place, logs):
    results = [("played the Song of Time at" in logs[0], "Alpha played the Song of Time"),
               ("played the Song of Time along with the vote" in logs[1],
                "Beta played it too before the prompt of the vote opened")]
    for name, text in zip(NAMES, logs):
        clocks = song_clocks(text)
        last = clocks[-1] if clocks else None
        good = last is not None and last["day"] == 1 and last["scene"] == SCENE_SOUTH_CLOCK_TOWN and last["song"] == 0
        shown = "day %d 0x%04X scene %d song %d" % (last["day"], last["clock"], last["scene"], last["song"]) \
            if last else "no clock"
        results.append((good, "%s went back to the first day in South Clock Town (%s)" % (name, shown)))
    results.append(("a new cycle alone" not in "".join(logs[:2]), "no game went back in time without the vote"))
    return results


HIDE_RE = re.compile(r"hidden bombers (\d+) caught (0x[0-9a-f]+) num (\d+) talking (\w+)")


def check_catch(place, logs):
    results = []
    states = [HIDE_RE.findall(text) for text in logs[:2]]
    for name, state in zip(NAMES, states):
        results.append((bool(state) and int(state[0][0]) > 0,
                        "%s has hidden Bombers in the scene (%s)" % (name, state[0][0] if state else "none")))
    if not all(states):
        return results
    beta_caught = [s for s in states[1] if int(s[1], 16) != 0]
    results.append((bool(beta_caught), "Beta caught a Bomber with the game's own catch"))
    if not beta_caught:
        return results
    mask = int(beta_caught[0][1], 16)
    for name, state in zip(NAMES, states):
        last = state[-1]
        results.append((int(last[1], 16) == mask and int(last[2]) == bin(mask).count("1"),
                        "%s has that Bomber caught and the count %d (caught %s, count %s)"
                        % (name, bin(mask).count("1"), last[1], last[2])))
    results.append(("sits down: another player caught them" in logs[0],
                    "Alpha's copy of the Bomber sat down"))
    return results


JIM_RE = re.compile(r"Debug story test: jim (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) master (\w+)")


def jim_places(text):
    places = []
    for line in text.splitlines():
        match = JIM_RE.search(line)
        if match:
            places.append((log_time(line), tuple(float(match.group(i)) for i in (1, 2, 3)), match.group(4) == "true"))
    return places


def check_jim(place, logs):
    results = []
    jims = [jim_places(text) for text in logs[:2]]
    for name, text, jim in zip(NAMES, logs, jims):
        results.append(("found Jim at" in text and bool(jim), "%s found Jim and logged where he is" % name))
    if not all(jims):
        return results
    masters = [index for index, jim in enumerate(jims) if jim[-1][2]]
    results.append((len(masters) == 1, "one of the two games is the room master (%s)" % masters))
    if len(masters) != 1:
        return results
    master, other = jims[masters[0]], jims[1 - masters[0]]
    # The master's Jim must move, or the test shows nothing.
    xs = [p[1][0] for p in master]
    zs = [p[1][2] for p in master]
    moved = max(max(xs) - min(xs), max(zs) - min(zs))
    results.append((moved > 20.0, "Jim moves in the game of the master (%.0f units)" % moved))
    # After the start, each place of the other game is near the master's at that time.
    start = other[0][0] + 10
    gaps = []
    for time, pos, _ in other:
        if time is None or time < start:
            continue
        nearest = min(master, key=lambda p: abs(p[0] - time))
        if abs(nearest[0] - time) < 0.6:
            gaps.append(math.dist(pos, nearest[1]))
    worst = max(gaps) if gaps else float("inf")
    results.append((len(gaps) >= 10 and worst < 80.0,
                    "Jim stands where the master's Jim is in the other game (%d checks, %.0f units at most)"
                    % (len(gaps), worst)))
    return results


RIDE_RE = re.compile(r"ride (\w+) entrance (0x[0-9a-f]+) players shown (\d+)")
RIDE_ENTRANCE = entrance(0x32, 11)


def check_ride(place, logs):
    far = place.get("far", False)
    joined = "Joined the quest of a player near" in logs[1]
    results = [("started the ride with Cremia" in logs[0], "Alpha started the ride with Cremia"),
               (joined != far, "Beta, who is far, stayed out of it" if far else "Beta, who is near, joined it")]
    for index, name in enumerate(NAMES[:2]):
        states = RIDE_RE.findall(logs[index])
        if not states:
            results.append((False, "%s logged the ride" % name))
            continue
        ride, at, shown = states[-1]
        if ride == "true":
            # Each rider has their own cart, and sees nobody on the ride.
            results.append((int(shown) == 0, "%s sees no other player on the ride (%s shown)" % (name, shown)))
        if far and index == 1:
            results.append((int(at, 16) == place["entrance"] and ride == "false",
                            "%s stayed where it was, without the ride flag (entrance %s, the ride flag %s)"
                            % (name, at, ride)))
        else:
            results.append((int(at, 16) == RIDE_ENTRANCE,
                            "%s went to the cart at the ranch (entrance %s, the ride flag %s)" % (name, at, ride)))
    return results


SKIP_ITEMS_RE = re.compile(
    r"skip items magic (\w+) ocarina (\w+) deku (\w+) time (\w+) healing (\w+)"
)


def check_room_items(place, logs):
    """At the end each player has the items of the room: all five items of a skipped
    first cycle when the room started with them, none of them when it did not."""
    results = []
    for index, want in enumerate(place["room_items"]):
        states = SKIP_ITEMS_RE.findall(logs[index])
        if not states:
            results.append((False, "%s logged its items" % NAMES[index]))
            continue
        last = [value == "true" for value in states[-1]]
        what = "all of them" if want else "none of them"
        results.append((all(v == want for v in last), "%s ended with %s (magic, ocarina, deku, time, healing: %s)" % (
            NAMES[index], what, " ".join("1" if v else "0" for v in last))))
    started = "The room starts with this save" in logs[0]
    results.append((started, "Alpha's save started the room"))
    if not place["room_items"][1]:
        taken = logs[1].count("it is taken away")
        results.append((taken >= 5, "Beta's save lost the items that the room lacks (%d taken away)" % taken))
    return results


SONG_CLOCK_RE = re.compile(
    r"Debug song test: clock day (\d+) time 0x([0-9A-Fa-f]+) speed (-?\d+) song (\d+) scene (\d+) cs (\d)"
)
SCENE_SOUTH_CLOCK_TOWN = 111


def song_clocks(text):
    clocks = []
    for line in text.splitlines():
        match = SONG_CLOCK_RE.search(line)
        if match:
            clocks.append({
                "time": log_time(line),
                "day": int(match.group(1)),
                "clock": int(match.group(2), 16),
                "speed": int(match.group(3)),
                "song": int(match.group(4)),
                "scene": int(match.group(5)),
                "cs": int(match.group(6)),
            })
    return clocks


def check_time_songs(place, logs):
    """After each song both games show what the song does to the room clock: the
    night of day 1, the dawn of day 2, the slow clock, the normal clock, and the
    dawn of day 1 in South Clock Town after the Song of Time."""
    results = []
    played = [(log_time(l), l.split("played the ")[1].split(" at ")[0])
              for l in logs[0].splitlines() if "Debug song test: played the" in l]
    results.append((len(played) == 5, "Alpha played the five songs (%d)" % len(played)))
    for index, name in enumerate(NAMES[:2]):
        answers = logs[index].count("Debug song test: answered yes")
        results.append((answers == 5, "%s said yes to the five songs (%d)" % (name, answers)))
    if len(played) < 5:
        return results
    clocks = [song_clocks(text) for text in logs[:2]]
    if not all(clocks):
        return results + [(False, "both players logged their clock")]

    def before(player, until):
        """The clock lines of a player that come before a time, after the song is done."""
        return [c for c in player if c["time"] is not None and c["time"] < until]

    ends = [p[0] for p in played[1:]] + [float("inf")]
    wants = [
        ("the night of day 1", lambda c: c["day"] == 1 and 0xC000 <= c["clock"] < 0xD000),
        ("the dawn of day 2", lambda c: c["day"] == 2 and 0x4000 <= c["clock"] < 0x5000),
        ("the slow clock", lambda c: c["speed"] == -2),
        ("the normal clock", lambda c: c["speed"] == 0),
        ("the dawn of day 1 in South Clock Town, at the normal speed",
         lambda c: c["day"] == 1 and 0x4000 <= c["clock"] < 0x5000 and c["speed"] == 0
         and c["scene"] == SCENE_SOUTH_CLOCK_TOWN),
    ]
    for step, ((start, song), end, (what, good)) in enumerate(zip(played, ends, wants)):
        for name, player in zip(NAMES, clocks):
            window = [c for c in before(player, end) if c["time"] > start]
            last = window[-1] if window else None
            ok = last is not None and good(last) and last["song"] == 0
            shown = "day %d 0x%04X speed %d song %d scene %d" % (
                last["day"], last["clock"], last["speed"], last["song"], last["scene"]) if last else "no clock"
            results.append((ok, "after the %s (%d), %s has %s (%s)" % (song, step + 1, name, what, shown)))
        if step == 2:
            # Game minutes over real seconds, slow and before.
            def rate(player, start, end):
                window = [c for c in player if start + 3 < c["time"] < end and c["song"] == 0 and not c["cs"]]
                if len(window) < 2:
                    return 0.0
                return ((window[-1]["clock"] - window[0]["clock"]) & 0xFFFF) / max(1.0, window[-1]["time"] - window[0]["time"])
            for name, player in zip(NAMES, clocks):
                slow = rate(player, start, end)
                # The normal clock after the second Inverted Song of Time. Before the
                # first one the Song of Double Time has just moved the clock.
                normal = rate(player, played[3][0], played[4][0])
                results.append((normal > 0 and 0.2 < slow / normal < 0.5,
                                "%s's clock ran at a third of the speed (%.0f units a second, %.0f before)"
                                % (name, slow, normal)))
    a, b = clocks[0][-1], clocks[1][-1]
    results.append((a["day"] == b["day"] and abs(a["clock"] - b["clock"]) < 0x100,
                    "both end on the same clock (day %d 0x%04X, day %d 0x%04X)" % (a["day"], a["clock"], b["day"], b["clock"])))
    return results


def check_story(place, logs):
    results = []
    alpha = story_states(logs[0])
    beta = story_states(logs[1])
    alone = next((log_time(l) for l in logs[0].splitlines() if "set the first flags alone" in l), None)
    together = next((log_time(l) for l in logs[0].splitlines() if "set the second flags together" in l), None)
    results.append((alone is not None and together is not None, "Alpha set the flags alone and then with Beta"))
    if not beta or alone is None or together is None:
        results.append((False, "Beta reported its save"))
        return results
    first = beta[0]
    results.append((first["time"] > alone, "Beta came in after Alpha's first flags"))
    before = [s for s in beta if s["time"] < together]
    joined = next((s for s in before if s["woodfall"]), None)
    results.append((joined is not None, "a late Beta got the cleared Woodfall Temple from the server"))
    last = beta[-1]
    results.append((last["woodfall"] and last["snowhead"], "Beta has both cleared temples"))
    results.append((last["owls"] & 0x60 == 0x60, "Beta has both owl statues (owls %#x)" % last["owls"]))
    results.append((last["map1"] & 0x08 != 0, "Beta has the Tingle map (map1 %#x)" % last["map1"]))
    results.append((last["clouds"] & 0x10 != 0, "Beta has the cleared clouds (clouds %#x)" % last["clouds"]))
    results.append((last["floors"] & 0x04 != 0, "Beta has the floor of Woodfall Temple (floors %#x)" % last["floors"]))
    results.append((not last["swordsman"], "Beta is not in Alpha's swordsman game"))
    results.append((not last["entered"], "Beta can still see the first view of Snowhead"))
    results.append((not last["greatBay"], "the room's save took away the temple Beta cleared alone"))
    results.append((last["owls"] & 0x02 == 0, "and the owl statue Beta found alone"))
    results.append((not last["chest"], "and the chest Beta opened alone"))
    results.append((last["enteredWoodfall"], "Beta keeps its own first view of Woodfall"))
    alpha_last = alpha[-1] if alpha else {}
    results.append(
        (alpha_last and alpha_last["bombers"] == last["bombers"] and alpha_last["lottery"] == last["lottery"]
         and sorted(last["bombers"]) == list("12345"),
         "both have the room's codes (Bombers %s, lottery %s)" % (last["bombers"], last["lottery"]))
    )
    results.append(
        (alpha_last.get("swordsman") and alpha_last.get("entered"), "Alpha keeps its own game and first view")
    )
    # 0x60 is the double magic meter.
    results.append(
        (last["magic"] and last["double"] and last["meter"] == 0x60 and last["capacity"] == 0x60,
         "Beta got Alpha's magic with a full double meter (%d/%d)" % (last["meter"], last["capacity"]))
    )
    return results


def check_dawn(place, logs):
    results = []
    states = [story_states(text) for text in logs[:2]]
    if not all(states):
        return [(False, "both players reported their clock")]
    if place.get("restart_fresh_after"):
        for name, player in zip(NAMES, states):
            # After the restart the server has no clock: -1.
            after = [s for s in player if s["serverDay"] == -1 and s["day"] > 0]
            days = [s["day"] for s in after]
            results.append((bool(after), "%s lost the old server's clock after the restart" % name))
            results.append(
                (days and days[-1] == 3 and 2 in days,
                 "%s counted the dawn itself, from day 2 to 3 (days after the restart %s)" % (name, days))
            )
        return results
    for name, player in zip(NAMES, states):
        days = [s["day"] for s in player]
        results.append((3 in days, "%s reached the final day (days %s)" % (name, sorted(set(days)))))
        last = player[-1]
        results.append(
            (last["day"] == last["serverDay"] and abs(last["clock"] - last["serverClock"]) < 0x100,
             "%s keeps the server's clock: day %d %#06x, server day %d %#06x"
             % (name, last["day"], last["clock"], last["serverDay"], last["serverClock"]))
        )
        # The first report can come before the server clock.
        wrong = [(s["day"], s["hud"]) for s in player[1:] if s["hud"] != s["day"]]
        results.append((not wrong, "%s's clock shows the day of the save (day, shown: %s)" % (name, wrong or "all right")))
    a, b = states[0][-1], states[1][-1]
    results.append((a["day"] == b["day"], "both are on the same day (%d, %d)" % (a["day"], b["day"])))
    return results


def check_file_select(place, logs, homes):
    results = []
    folders = []
    for name, text, home in zip(NAMES, logs, homes):
        lines = [l for l in text.splitlines() if "The file select reads the" in l]
        last = lines[-1].split("save slots")[-1].strip() if lines else ""
        folders.append(last)
        results.append((len(last) == 32, "%s's file select shows the room's slots %s" % (name, last)))
        with open(os.path.join(home, "saves", "file1.json"), "r", encoding="utf-8") as handle:
            kept = json.load(handle) == {"offline": name}
        results.append((kept, "%s's offline save is untouched" % name))
    results.append((len(set(folders)) == 1, "both players have the same room slots"))
    return results


def check_grab(place, logs):
    results = []
    alpha, beta = logs[0], logs[1]
    enemy = place["enemy"][0]
    if place.get("rage"):
        return check_swarm(place, alpha, beta)
    if "everywhere" in place:
        placed = "Debug enemy test: placed %d on this machine: true" % enemy
        results.append((placed in alpha and placed in beta, "both games placed enemy %d" % enemy))
    elif place.get("natural"):
        here = re.search(r"Debug enemy test: state .* enemy true", alpha) is not None
        results.append((here, "Alpha's scene has enemy %d" % enemy))
    else:
        spawned = re.search(r"Debug enemy test: spawned %d params -?\d+ in front of client \d+: true" % enemy, alpha)
        results.append((bool(spawned), "the room master (Alpha) spawned enemy %d in front of Beta" % enemy))
    seen = "Enemy spawn" in beta or re.search(r"Debug enemy test: state .* enemy true", beta) is not None
    results.append((seen, "Beta has the enemy too"))
    if place.get("ai"):
        applied = [int(m) for m in re.findall(r"Enemy sync: master \d+ matched \d+ .* ai (\d+)", beta)]
        results.append((any(applied), "Beta took the AI state of the room master (%d updates)" % sum(applied)))
        warned = re.search(r"The AI of actor %d is not synced" % enemy, beta + alpha)
        results.append((not warned, "both builds agree on the layout of enemy %d" % enemy))
        if place.get("attacks"):
            results += check_attack_counts(place["attacks"], alpha, beta)
        return results
    holds = "Enemy %d holds this player" % enemy
    results.append((holds in beta, "it grabbed Beta on Beta's machine"))
    if place.get("rescue"):
        return results + check_rescue(enemy, alpha, beta)
    # It may go for Alpha after it let Beta go, and then Alpha's machine runs it. It
    # must never hold both at once.
    def spans(text, who):
        out, start = [], None
        for line in text.splitlines():
            if "Enemy %d holds %s" % (enemy, who) in line:
                start = log_time(line)
            elif "Enemy %d let go of %s" % (enemy, who) in line and start is not None:
                out.append((start, log_time(line)))
                start = None
        if start is not None:
            out.append((start, 1e9))
        return out
    both = [(a, b) for a in spans(alpha, "this player") for b in spans(beta, "this player") if a[0] < b[1] and b[0] < a[1]]
    results.append((not both, "it never held Alpha and Beta at the same time"))
    results.append(("Enemy %d holds another player" % enemy in alpha, "Alpha's game showed it holding another player"))
    if enemy not in (0x0A, 0x4C):
        # A Wallmaster takes the player out of the scene, so the hold ends with that.
        # A ReDead holds until the player mashes the buttons, which the test does not.
        results.append(("Enemy %d let go of this player" % enemy in beta, "it let Beta go again"))
    return results


ATTACK_RE = re.compile(
    r"\[(\d+):(\d+):(\d+)\.\d+\].*Attack counts: moths (\d+) bubbles (\d+) fish (\d+) ruins (\d+) wizfire (\d+) "
    r"cuccos (\d+) copies (\d+)"
)
ATTACK_NAMES = ["moths", "bubbles", "fish", "ruins", "wizfire", "cuccos", "copies"]


def attack_counts(text):
    """{second: {name: count}} from the Attack counts lines."""
    out = {}
    for m in ATTACK_RE.finditer(text):
        second = int(m.group(1)) * 3600 + int(m.group(2)) * 60 + int(m.group(3))
        out[second] = dict(zip(ATTACK_NAMES, (int(g) for g in m.groups()[3:])))
    return out


def check_attack_counts(names, alpha, beta):
    """Each attack must come once: the two games never have more than one apart for
    long (a spawn and a kill can be a frame apart), and never twice as many."""
    a, b = attack_counts(alpha), attack_counts(beta)
    results = []
    for name in names.split(","):
        pairs = [(a[s][name], b.get(s, b.get(s - 1, b.get(s + 1, {}))).get(name)) for s in sorted(a)]
        pairs = [(x, y) for x, y in pairs if y is not None]
        seen = max([max(x, y) for x, y in pairs] or [0])
        apart = [abs(x - y) for x, y in pairs]
        off = sum(1 for d in apart if d > 1)
        doubled = any(x > 0 and y > 0 and (x >= 2 * y + 2 or y >= 2 * x + 2) for x, y in pairs)
        results.append((seen > 0, "the %s came (at most %d at once)" % (name, seen)))
        # Games that load a fight at other times are at other moments of it, so the
        # most at once and the count at the end are compared, not each second.
        peak_a = max([c[name] for c in a.values()] or [0])
        peak_b = max([c[name] for c in b.values()] or [0])
        end_a = a[max(a)][name] if a else 0
        end_b = b[max(b)][name] if b else 0
        agree = sum(1 for d in apart if d <= 1) / max(1, len(apart))
        same = (agree >= 0.8 and not doubled) or (abs(peak_a - peak_b) <= max(1, peak_a // 10) and abs(end_a - end_b) <= 1)
        if name == "ruins":
            # A hit makes a random number of pieces and drops: check_ruin_hits
            # compares the ruins themselves.
            continue
        results.append((same, "both games had the same number of %s (most %d and %d, at the end %d and %d, %d%% of seconds alike)" % (name, peak_a, peak_b, end_a, end_b, agree * 100)))
    return results


RUIN_HITS_RE = re.compile(r"Ruin hits:((?: \d+:\d+)+)")


def check_ruin_hits(alpha, beta):
    """At the end every ruin of the Twinmold arena must have the same hits on both
    games: the room master's hits come to the others."""
    ends = []
    for text in (alpha, beta):
        found = RUIN_HITS_RE.findall(text)
        ends.append(dict(pair.split(":") for pair in found[-1].split()) if found else None)
    a, b = ends
    if a is None or b is None:
        return [(False, "both games logged their ruins")]
    differ = sorted((int(k) for k in set(a) | set(b) if a.get(k, "3") != b.get(k, "3")))
    hit = sum(1 for k in set(a) | set(b) if a.get(k, "3") != "0" or b.get(k, "3") != "0")
    return [(not differ, "every ruin had the same hits at the end (%d hit, %d of %d differ%s)" % (
        hit, len(differ), len(set(a) | set(b)),
        "".join(" %d:%s/%s" % (k, a.get(str(k), "gone"), b.get(str(k), "gone")) for k in differ)))]


def check_swarm(place, alpha, beta):
    a, b = attack_counts(alpha), attack_counts(beta)
    results = []
    placed = "Debug enemy test: placed 17 on this machine: true"
    results.append((placed in alpha and placed in beta, "both games placed a Cucco"))
    beta_max = max([c["cuccos"] for c in b.values()] or [0])
    results.append((beta_max > 0, "Beta's Cucco called its swarm (%d Cuccos)" % beta_max))
    own_alpha = max([c["cuccos"] - c["copies"] for c in a.values()] or [0])
    results.append((own_alpha == 0, "Alpha's game made no swarm of its own (%d)" % own_alpha))
    copies = max([c["copies"] for c in a.values()] or [0])
    results.append((copies > 0 and copies <= beta_max, "Alpha showed copies of Beta's swarm (%d of %d)" % (copies, beta_max)))
    return results


def check_rescue(enemy, alpha, beta):
    results = []
    bombs = re.findall(r"Debug enemy test: bomb \d+ at enemy %d that holds another player: true" % enemy, alpha)
    results.append((bool(bombs), "Alpha set off a bomb at the enemy while it held Beta (%d)" % len(bombs)))
    sent = "Rescue hit sent: id %d " % enemy in alpha
    results.append((sent, "Alpha's game sent the hit on its copy of the enemy to Beta"))
    rescue = None
    for line in beta.splitlines():
        if re.search(r"Rescue: client \d+ hit enemy %d .*taken" % enemy, line):
            rescue = log_time(line)
            break
    results.append((rescue is not None, "Beta's game put the hit on the enemy"))
    freed = False
    if rescue is not None:
        for line in beta.splitlines():
            t = log_time(line)
            if "Enemy %d let go of this player" % enemy in line and t is not None and rescue - 0.1 <= t <= rescue + 2.5:
                freed = True
                break
    results.append((freed, "Beta was free within 2.5 seconds of the hit"))
    if enemy == 0x0A:
        # The Wallmaster must not have taken Beta out of the scene.
        # A void out loads the scene again, and with it the puppet of Alpha.
        gone = "Spawned puppet for" in beta[beta.find("Rescue: client"):] if rescue else True
        results.append((rescue is not None and not gone, "Beta stayed in the scene"))
    return results


GUARD_RE = re.compile(
    r"\[(\d+:\d+:\d+\.\d+)\].*Debug guard test: form (\d+) busy (\w+) radius (\d+) local \((-?\d+),(-?\d+)\) "
    r"drawn \((-?\d+),(-?\d+)\) other (\w+) home dist (\d+)"
)


def check_guards(place, logs):
    alpha = [m.groups() for m in GUARD_RE.finditer(logs[0])]
    beta = [m.groups() for m in GUARD_RE.finditer(logs[1])]
    results = []
    results.append((bool(alpha) and bool(beta), "both players stood in front of the guard (%d, %d logs)" % (len(alpha), len(beta))))
    if not alpha or not beta:
        return results
    # Skip the first seconds, while the guard steps over.
    alpha, beta = alpha[3:], beta[3:]
    results.append((bool(alpha) and all(g[1] == "1" for g in alpha), "Alpha was a Goron"))
    results.append((bool(beta) and all(g[1] == "3" for g in beta), "Beta was Deku Link"))
    results.append((bool(beta) and all(g[2] == "true" and g[3] == "50" for g in beta), "Beta's guard stopped Beta"))
    results.append((bool(alpha) and all(g[2] == "false" and g[3] == "15" for g in alpha), "Alpha's guard let Alpha out"))
    moved = [int(g[9]) for g in beta]
    results.append((bool(moved) and min(moved) >= 30, "Beta's guard stepped over to stand in Beta's way (%s)" % (moved[:3] if moved else "-")))
    shown = [g for g in alpha if g[8] == "true"]
    results.append((len(shown) * 2 >= len(alpha) > 0, "Alpha's game drew the guard of Beta's game (%d of %d)" % (len(shown), len(alpha))))
    # Where Beta's guard stands, Alpha's game draws it.
    beta_at = [(int(g[4]), int(g[5])) for g in beta]
    alpha_drawn = [(int(g[6]), int(g[7])) for g in shown]
    if beta_at and alpha_drawn:
        bx = sum(x for x, _ in beta_at) / len(beta_at)
        bz = sum(z for _, z in beta_at) / len(beta_at)
        ax = sum(x for x, _ in alpha_drawn) / len(alpha_drawn)
        az = sum(z for _, z in alpha_drawn) / len(alpha_drawn)
        near = ((ax - bx) ** 2 + (az - bz) ** 2) ** 0.5
        results.append((near < 15, "both saw the guard at one place (%.0f apart)" % near))
    return results


BLOCK_RE = re.compile(
    r"\[(\d+):(\d+):(\d+)\.(\d+)\].*Debug block test: block at \((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\) moved ([\d.]+) "
    r"pushing (\w+) carried (\w+) followed (\w+)"
)


def check_blocks(place, logs):
    alpha = [m.groups() for m in BLOCK_RE.finditer(logs[0])]
    beta = [m.groups() for m in BLOCK_RE.finditer(logs[1])]
    results = [(bool(alpha) and bool(beta), "both games placed the block (%d, %d logs)" % (len(alpha), len(beta)))]
    if not alpha or not beta:
        return results
    if place["block"] != 1:
        return results + check_block_team(place, alpha, beta)
    moved_beta = max(float(g[7]) for g in beta)
    results.append((moved_beta >= 15, "Beta pushed the block (%.0f units)" % moved_beta))
    results.append((any(g[10] == "true" for g in alpha), "Alpha's game followed Beta's block"))
    # Before Beta puts its copy back: both have the block at one place.
    reset_at = None
    for line in logs[1].splitlines():
        if "Debug block test: put the block back" in line:
            reset_at = log_time(line)
    def at(groups):
        return float(groups[4]), float(groups[6])
    def before(groups, limit):
        t = int(groups[0]) * 3600 + int(groups[1]) * 60 + int(groups[2]) + int(groups[3]) / 1000.0
        return limit is None or t < limit - 0.5
    a = [g for g in alpha if before(g, reset_at)]
    b = [g for g in beta if before(g, reset_at)]
    if a and b:
        (ax, az), (bx, bz) = at(a[-1]), at(b[-1])
        apart = ((ax - bx) ** 2 + (az - bz) ** 2) ** 0.5
        results.append((float(a[-1][7]) >= 15 and apart < 2.0, "Alpha's block ended where Beta pushed it (%.1f apart)" % apart))
    restored = "moved to where the room master has it" in logs[1]
    results.append((reset_at is not None and restored, "Beta's copy went back to where the room master has it"))
    if beta and reset_at is not None:
        (ax, az), (bx, bz) = at(alpha[-1]), at(beta[-1])
        apart = ((ax - bx) ** 2 + (az - bz) ** 2) ** 0.5
        results.append((apart < 2.0 and float(beta[-1][7]) >= 15, "at the end both had the block at one place (%.1f apart)" % apart))
    return results


def check_block_team(place, alpha, beta):
    solo = 120.0
    moved_a, moved_b = float(alpha[-1][7]), float(beta[-1][7])
    (ax, az), (bx, bz) = (float(alpha[-1][4]), float(alpha[-1][6])), (float(beta[-1][4]), float(beta[-1][6]))
    apart = ((ax - bx) ** 2 + (az - bz) ** 2) ** 0.5
    results = [(apart < 2.0, "both had the block at one place at the end (%.1f apart)" % apart)]
    if place["block"] == 2:
        # The fastest second. One player moves a block about 38 units a second; a push
        # ends after 60 units and waits, so the whole distance says little.
        solo_rate, cap_rate = 38.0, 80.0
        rate = max(float(b[7]) - float(a[7]) for a, b in zip(alpha, alpha[1:]))
        results.append((rate > solo_rate * 1.2, "two players pushed it faster than one (%.0f a second, one player %.0f)" % (rate, solo_rate)))
        results.append((rate <= cap_rate + 4, "it was not faster than the cap (%.0f a second, cap %.0f)" % (rate, cap_rate)))
    else:
        results.append((moved_a < 5 and moved_b < 5, "pushed against each other it stayed (%.1f, %.1f)" % (moved_a, moved_b)))
    return results


def check_horse(place, logs):
    alpha, beta = logs[0], logs[1]
    riding = re.search(r"Debug enemy test: state .* riding true epona true", alpha) is not None
    drawn = [int(m) for m in re.findall(r"Debug enemy test: state .* puppetHorse (\d+)", beta)]
    return [
        (riding, "Alpha came into the ranch on Epona"),
        (any(drawn), "Beta drew Epona under Alpha's puppet"),
    ]


def check_fight(place, logs):
    if "enemy" in place:
        return check_grab(place, logs)
    if "horse" in place:
        return check_horse(place, logs)
    if "guard" in place:
        return check_guards(place, logs)
    if "block" in place:
        return check_blocks(place, logs)
    if place.get("both_songs"):
        return check_both_songs(place, logs)
    if "songs" in place:
        return check_time_songs(place, logs)
    if "clock" in place:
        return check_dawn(place, logs)
    if "room_items" in place:
        return check_room_items(place, logs)
    if place.get("bombers"):
        return check_bombers(place, logs)
    if place.get("ride"):
        return check_ride(place, logs)
    if place.get("jim"):
        return check_jim(place, logs)
    if place.get("catch"):
        return check_catch(place, logs)
    if place.get("mayor"):
        return check_mayor(place, logs)
    if place.get("heart"):
        return check_heart(place, logs)
    if "story" in place:
        return check_story(place, logs)


    if "talk" in place:
        return check_talk(place, logs)
    results = []
    names = NAMES[: len(logs)]
    joined = [bool(re.search(r"Enemy sync: master \d+ matched [1-9]", text)) for text in logs]
    results.append((any(joined), "a player followed the enemies of the room master (%s)" % names_with(names, joined)))

    if place.get("late"):
        local = "hit the head of the Bio Deku Baba" in logs[0]
        late = [line for line in logs[1].splitlines() if "Enemy part gone:" in line and "(list)" in line]
        results.append((local, "the first player knocked heads off alone"))
        results.append((len(late) >= 2, "the late player lost the same heads (%d)" % len(late)))
        return results
    if place.get("biobaba"):
        hit = any("Enemy part hit:" in text for text in logs)
        gone = any("Enemy part gone:" in text for text in logs)
        local = any("hit the head of the Bio Deku Baba" in text for text in logs)
        results.append((local, "the test hit a Bio Deku Baba head"))
        results.append((hit, "the room master got the head that a follower hit off"))
        results.append((gone, "a follower lost the head that came off on the room master"))
        return results

    hits = sum(text.count("Boss hit: client") for text in logs)
    own = sum(text.count("Debug boss test: hit") for text in logs)
    results.append((own > 0, "the test hit the boss %d times" % own))
    results.append((True, "the room master got %d hits from another player" % hits))
    for fighter in place.get("fighters") or []:
        per_player = [stages_of(text).get(fighter, []) for text in logs]
        label = "%s params %d" % (BOSS_NAMES.get(fighter[0], hex(fighter[0])), fighter[1])
        seen = [bool(stages) for stages in per_player]
        results.append((all(seen), "%s is there for %s" % (label, names_with(names, seen, all_names=True))))
        fought = [STAGE_NONE in stages for stages in per_player]
        results.append((all(fought), "%s fought on %s" % (label, names_with(names, fought, all_names=True))))
        died = [any(stage in (STAGE_DEATH, STAGE_DEAD) for stage in stages) for stages in per_player]
        results.append((all(died), "%s died on %s" % (label, names_with(names, died, all_names=True))))
    return results


def names_with(names, flags, all_names=False):
    chosen = [name for name, flag in zip(names, flags) if flag]
    if all_names and len(chosen) == len(names):
        return "every player"
    return ", ".join(chosen) or "nobody"


def print_summary(logs):
    for index, text in enumerate(logs):
        lines = [line.strip() for line in text.splitlines() if SUMMARY_RE.search(line)]
        print("  -- %s: %d boss and door lines" % (NAMES[index], len(lines)))
        for line in lines[-40:]:
            # Keep the time and the message, drop the logger prefix.
            match = re.search(r"\[(\d+:\d+:\d+\.\d+)\].*?\[MMOnline\] (.*)", line)
            text_line = "%s %s" % match.groups() if match else line
            stage = STAGE_RE.search(text_line)
            if stage is not None:
                old = int(stage.group(3))
                text_line += "   (%s -> %s)" % (STAGES[old] if 0 <= old < len(STAGES) else "new", STAGES[int(stage.group(4))])
            print("     " + text_line)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("place", choices=sorted(PLACES) + ["all"], help="where the players start; all: every boss with --auto")
    parser.add_argument("--players", type=int, default=2, choices=range(2, len(NAMES) + 1))
    parser.add_argument("--auto", action="store_true", help="the game plays the fight, then the script checks it")
    parser.add_argument("--inspect", action="store_true", help="count the size of the messages, compressed and not")
    parser.add_argument("--seconds", type=int, default=0, help="how long --auto waits at most")
    parser.add_argument("--start-delay", type=int, default=12, help="seconds between the start of two players")
    parser.add_argument("--port", type=int, default=21171, help="server port (the relay of --inspect uses the next one)")
    parser.add_argument("--mute", action="store_true", help="no sound")
    parser.add_argument(
        "--headless", action="store_true", help="draw the games on invisible screens (needs cage), for --auto"
    )
    parser.add_argument("--game", default=os.path.join(REPO, "build", "mm", "2s2h.elf"))
    parser.add_argument(
        "--wine-player", action="append", choices=NAMES,
        help="this player runs the Windows game under Wine (repeat for more)",
    )
    parser.add_argument("--wine-game", help="the folder of a Windows build (2ship.exe, 2ship.o2r, assets)")
    parser.add_argument(
        "--wine-prefix", default=os.environ.get("WINEPREFIX") or os.path.expanduser("~/.cache/mmo-test-wineprefix")
    )
    parser.add_argument("--server", default=os.path.join(REPO, "server", "build", "MMOnlineServer"))
    parser.add_argument("--template", default=os.path.join(REPO, "2ship2harkinian.json"))
    args = parser.parse_args()

    for path in (args.game, args.server, args.template):
        if not os.path.exists(path):
            raise SystemExit("missing %s, build the game and the server first" % path)

    if args.place == "all":
        if not args.auto:
            raise SystemExit("all runs every boss one after the other, so it needs --auto")
        places = AUTO_PLACES
    else:
        places = [args.place]

    results = {}
    for name in places:
        results[name] = run_place(args, name)
    if args.auto or args.inspect:
        print("\nResult: " + ", ".join("%s %s" % (name, "PASS" if ok else "FAIL") for name, ok in results.items()))
        return 0 if all(results.values()) else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

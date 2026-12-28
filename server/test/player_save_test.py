"""The player save on the server, with hidden games that sign in. Linux only, a few minutes.

Run it with python3 -B server/test/player_save_test.py. MMO_TEST_GAME is another game to test.
"""
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import time
import unittest
from types import SimpleNamespace

from mmo_proxy_test import WorldClient, PROTOCOL_VERSION, new_inflater, prepare_home, read_game_log, signal_game, start_game
from server_relay_test import ServerCase
from profiles_test import PASSWORD, SAVE, inventory, own
from virtual_keyboard import VirtualKeyboard

REPO = Path(__file__).resolve().parents[2]
GAME = os.environ.get("MMO_TEST_GAME", str(REPO / "build/mm/2s2h.elf"))
SOUTH_CLOCK_TOWN = 0x6F
# The flags of a game that runs now (SavingEnhancements_CanSave). Nothing is saved with them on.
IN_A_GAME = (0x801, 0x5208, 0x5A20, 0x3F01)
# The character, the item and the flag of its reward: Madame Aroma's bottle, the bottle of the beavers, the
# mayor's Heart Piece and the two of Anju's grandmother.
REWARDS = ((0x262, 0x25, 57 << 8 | 0x08), (0x18D, 0x12, 23 << 8 | 0x80), (0x26F, 0x70, 60 << 8 | 0x10),
           (0x243, 0x70, 50 << 8 | 0x04), (0x243, 0x70, 50 << 8 | 0x02))

# Sold out: the special item of the Curiosity Shop, and the Heart Piece of the business scrub.
SOLD = (33 << 8 | 0x04, 53 << 8 | 0x02)
SOUTH_ENTRANCE = 0xD800


class PlayerSaves(ServerCase):
    security = ("tls=0",)

    # MARK: - Helpers

    def client(self, name="Alpha", create=None, **state):
        """A player without a game. create: signs in with a new or an old account."""
        c = WorldClient.__new__(WorldClient)
        c.sock, c.inflater = socket.create_connection(("127.0.0.1", self.port), timeout=5), new_inflater()
        self.addCleanup(c.sock.close)
        c.send(dict(type="HANDSHAKE", room="default", session="",
                    state=dict(name=name, version=PROTOCOL_VERSION, **state)))
        self.assertTrue(c.expect("ROOM_INFO"))
        if create is not None:
            time.sleep(0.6)
            c.send(dict(type="PROFILE_AUTH", password=PASSWORD, register=create))
            c.profile = c.expect("PROFILE")
            self.assertTrue(c.profile)
        return c

    def account(self, name="Alpha", bottle=0x13, own=None):
        """An account with a save, so that the game makes its file. Without `own` it is from an older game."""
        c = self.client(name, create=True)
        items = inventory(bottle)
        if bottle == 255:
            items["slots"][0] = 255
        items["items"][0] = 0  # the Ocarina of Time
        save = dict(SAVE, inventory=items, health=48, **({"own": own} if own else {}))
        c.send(dict(type="PROFILE_SAVE", save=save))
        self.assertTrue(c.expect("PROFILE_SAVED"))
        c.sock.close()
        time.sleep(0.3)

    def game(self, home, name="Alpha", index=0):
        """Starts a game on the file select. home: the computer of the player."""
        root = self.state.parent
        folder = root / home
        if not folder.exists():
            prepare_home(str(REPO), str(REPO / "2ship2harkinian.json"), str(folder), name, self.port,
                         extra_cvars=dict(FlagSync=1, QuestSync=1, StorySync=1, Chat=1, DebugQuestTest=1))
            config = folder / "2ship2harkinian.json"
            settings = json.loads(config.read_text())
            settings["WarpPoints"] = {}
            settings["CVars"]["gEnhancements"]["Cutscenes"]["SkipToFileSelect"] = 1
            settings["CVars"].setdefault("gCheats", {}).update(InfiniteHealth=0, InfiniteRupees=0)
            config.write_text(json.dumps(settings))
        else:
            for log in (folder / "logs").glob("*"):
                log.unlink()
            (folder / "mmonline_test_commands.txt").unlink(missing_ok=True)
        game = SimpleNamespace(home=folder, commands=folder / "mmonline_test_commands.txt", index=index)
        with (root / (home + ".out")).open("w") as out:
            game.process = start_game(SimpleNamespace(game=GAME, headless=True), str(folder), dict(os.environ), out, index)
        self.addCleanup(self.stop, game)
        return game

    def stop(self, game):
        """As when the game crashes: it cannot write anything any more."""
        if game.process.poll() is None:
            signal_game(game.process, signal.SIGKILL)
            game.process.wait(timeout=5)

    def wait(self, game, text, count=1, seconds=45):
        end = time.monotonic() + seconds
        while True:
            log = read_game_log(str(game.home))
            if log.count(text) >= count:
                return log
            self.assertIsNone(game.process.poll(), "the game closed")
            self.assertLess(time.monotonic(), end, "no %r in the log, it ends with:\n%s" % (text, log[-1500:]))
            time.sleep(0.2)

    def sign_in(self, game):
        keyboard = VirtualKeyboard(str(self.state.parent / ("wl-%d" % game.index)))
        try:
            time.sleep(0.8)
            keyboard.tap("/")
            time.sleep(0.5)
            keyboard.type("login")
            keyboard.tap("enter")
            time.sleep(0.6)
            keyboard.type(PASSWORD)
            keyboard.tap("enter")
        finally:
            keyboard.close()

    def play(self, home, name="Alpha", index=0):
        """A game that has signed in and is in Clock Town with the save of the server."""
        game = self.game(home, name, index)
        self.wait(game, "The file select reads the room's save slots")
        time.sleep(3)
        self.sign_in(game)
        game.started = self.wait(game, "Took the save of the server")
        self.wait(game, "Quest state {")
        self.finish_talks(game)
        return game

    def quest_state(self, game):
        return json.loads(read_game_log(str(game.home)).split("Quest state ")[-1].split("\n")[0])

    def finish_talks(self, game):
        """Reads the texts of the first visit. The game saves nothing before that."""
        end, quiet = time.monotonic() + 60, 0
        while quiet < 4:
            self.assertLess(time.monotonic(), end, "a talk or a cutscene does not end")
            state = self.quest_state(game)
            is_busy = state["text"][0] or state["cs"][1] or state["player"][2] or state["cs"][0] != -1
            quiet = 0 if is_busy else quiet + 1
            if state["text"][0]:
                self.run_commands(game, "press 0x8000 2")
            time.sleep(0.5)

    def run_commands(self, game, *lines):
        with game.commands.open("a") as file:
            file.write("".join(line + "\n" for line in lines))
        done = game.commands.read_text().count("\n")
        self.wait(game, "Quest test: ran", done)

    def give_sword(self, game):
        """The room gets the Great Fairy's Sword. The command "fill" lets Takkuri take it from the player."""
        self.run_commands(game, "item 16")
        end = time.monotonic() + 15
        while '"item":16' not in json.dumps(self.world_items()).replace(" ", ""):
            self.assertLess(time.monotonic(), end, "the room never got the sword")
            time.sleep(0.2)

    def hearts(self, own):
        """All the hearts, in pieces."""
        return own["hearts"] // 4 + (own["quest"] >> 28)

    def bottles(self, own):
        return sum(item != 255 for item in own["items"][18:24])

    def give_rewards(self, game):
        for reward in REWARDS:
            self.run_commands(game, "reward %d %d %d" % reward)

    def world_items(self):
        return json.loads(self.state.read_text())["rooms"]["default"]

    def own(self, game):
        count = read_game_log(str(game.home)).count("Quest own")
        self.run_commands(game, "own")
        return json.loads(self.wait(game, "Quest own", count + 1).split("Quest own ")[-1].split("\n")[0])

    def cycle_flags(self, game):
        """The flags that a new cycle turns off and that are on."""
        self.run_commands(game, "cycleflags")
        found = re.findall(r"flags of the cycle: (\[.*\])", read_game_log(str(game.home)))[-1]
        # Options of the test settings set these two in every cycle.
        return [flag for flag in json.loads(found) if flag not in ("event 12:20", "event 73:04")]

    def record(self, name="Alpha"):
        path, = Path(str(self.state) + ".players").glob("*-%s.json" % ("direct:" + name).encode().hex())
        return json.loads(path.read_text())

    def wait_saved(self, name="Alpha", seconds=30, **wanted):
        end = time.monotonic() + seconds
        while True:
            save = self.record(name)["save"]
            if "own" in save and all(save["own"].get(key, save.get(key)) == value for key, value in wanted.items()):
                return save
            self.assertLess(time.monotonic(), end, "the server never got %s, but %s" % (
                wanted, {key: save.get("own", {}).get(key, save.get(key)) for key in wanted}))
            time.sleep(0.2)

    def same(self, first, second, *keys, but=()):
        keys = keys or [key for key in first if key not in but]
        self.assertEqual({key: first[key] for key in keys}, {key: second[key] for key in keys})

    def sing(self):
        """Everybody else plays the Song of Time."""
        other = self.client("Beta", isSaveLoaded=True)
        other.send(dict(type="SOT_REQUEST"))
        other.send(dict(type="SOT_VOTE", agree=True))
        self.assertTrue(other.expect("SOT_RESET"))
        other.sock.close()
        time.sleep(0.3)

    # MARK: - Tests

    def test_new_computer(self):
        """Everything comes back on a computer that has no file, and only once."""
        self.account()
        first = self.play("first")
        self.give_sword(first)
        self.run_commands(first, "fill 3", "rupees 77")
        played = self.own(first)
        self.wait_saved(bank=1003, rupees=77)
        self.stop(first)
        second = self.play("second")
        self.same(played, self.own(second))
        self.assertEqual(played["items"][16], 255)  # still stolen, the room must not give it back
        self.assertEqual(self.quest_state(second)["scene"], SOUTH_CLOCK_TOWN)
        # The room must not give its items a second time.
        self.wait_saved(bank=1003, hearts=played["hearts"], keys=played["keys"], fairies=played["fairies"])

    def test_edited_file(self):
        """The server corrects a file that was changed while the game was closed."""
        self.account()
        game = self.play("home")
        self.run_commands(game, "fill 2", "rupees 60")
        played = self.own(game)
        self.wait_saved(bank=1002, rupees=60)
        self.stop(game)
        path, = (game.home / "saves/online").glob("*/file1.json")
        data = json.loads(path.read_text())
        info = data["newCycleSave"]["save"]["saveInfo"]
        info["highScores"][0] = 4999
        info["playerData"].update(rupees=99, healthCapacity=320, health=320)
        info["inventory"].update(dungeonKeys=[9] * 9, strayFairies=[15] * 10)
        info["inventory"]["questItems"] |= 3 << 28
        info["weekEventReg"] = [255] * 100
        info["skullTokenCount"] = 30 << 16 | 30
        info["permanentSceneFlags"][0x26].update(switch0=0xFFFFFFFF)
        path.write_text(json.dumps(data))
        game = self.play("home")
        self.same(played, self.own(game))
        updated = re.search(r"different here: (.*)", game.started).group(1)
        for part in ("bank", "rupees", "hearts", "keys, fairies and tokens", "flags", "scarecrow song", "D-pad"):
            self.assertIn(part, updated)

    def test_missed_song_and_moon(self):
        """The others play the Song of Time, and later the moon falls, while this player is away."""
        self.account()
        game = self.play("home")
        self.give_sword(game)
        self.run_commands(game, "allflags", *("flag %d 0" % event for event in IN_A_GAME), "fill 1", "rupees 40")
        played = self.own(game)
        self.assertTrue(self.cycle_flags(game))
        self.wait_saved(bank=1001, rupees=40)
        self.stop(game)
        self.sing()

        game = self.play("home")
        after = self.own(game)
        self.assertEqual((after["cycle"], after["rupees"]), (2, 0))
        self.assertEqual(self.cycle_flags(game), [])
        self.same(played, after, "bank", "hearts")
        self.assertEqual((after["keys"][:4], after["fairies"][:4], after["tokens"], after["stolen"], after["song"]),
                         ([0] * 4, [0] * 4, [0, 0], [0, 0], []))
        # What Takkuri took is back: an empty bottle and the Great Fairy's Sword.
        self.assertEqual((after["items"][19], after["items"][16]), (0x12, 0x10))
        kept = after

        self.run_commands(game, "fill 5", "rupees 90")
        self.wait_saved(bank=1005, rupees=90)
        self.stop(game)
        self.stop_server()
        state = json.loads(self.state.read_text())
        state["rooms"]["default"].update(visited=True, day=4, time=0x4000)
        self.state.write_text(json.dumps(state))
        self.start_server()
        game = self.play("home")
        crashed = self.own(game)
        self.assertEqual((crashed["cycle"], crashed["rupees"]), (3, 0))
        self.assertEqual(self.cycle_flags(game), [])
        self.same(kept, crashed, "bank", "hearts", "events", "keys", "fairies", "tokens", "stolen", "song")

    def assert_count(self, game, bottles, hearts):
        own = self.own(game)
        self.assertEqual((self.bottles(own), self.hearts(own)), (bottles, hearts))

    def edit_record(self, name, change):
        path, = Path(str(self.state) + ".players").glob("*-%s.json" % ("direct:" + name).encode().hex())
        record = json.loads(path.read_text())
        change(record["save"])
        path.write_text(json.dumps(record))

    def test_rewards(self):
        """What characters gave to the room reaches a player who comes later, and each player only once."""
        for name in ("Alpha", "Beta"):
            self.account(name, own=dict(own(), bank=0, hearts=48, quest=0, maps=[0] * 10, keys=[-1] * 9, song=[],
                                        fairies=[0] * 10, tokens=[0, 0], stolen=[0, 0], events=[0] * 100, rewards=[]))
        alpha = self.play("alpha")
        self.give_rewards(alpha)  # nobody else is there
        self.assert_count(alpha, 3, 15)
        beta = self.play("beta", "Beta", 1)
        self.assert_count(beta, 3, 15)
        rewards = self.own(beta)["rewards"]
        self.wait_saved("Beta", rewards=rewards)
        self.wait_saved("Alpha", rewards=rewards)
        self.stop(beta)
        self.stop(alpha)
        # A new computer, and the old one again.
        self.assert_count(self.play("other", "Beta", 1), 3, 15)
        self.assert_count(self.play("alpha"), 3, 15)

    def test_missed_bottles(self):
        """A player whose flags came without the bottle gets it. Takkuri's bottle stays with the shop."""
        self.account(bottle=255)
        game = self.play("home")
        self.give_rewards(game)
        self.assert_count(game, 2, 15)
        self.wait_saved(rewards=self.own(game)["rewards"])
        self.stop(game)

        def lose(save):
            save["inventory"]["items"][19] = 255
        self.edit_record("Alpha", lose)
        game = self.play("home")
        self.assert_count(game, 2, 15)
        time.sleep(3)
        self.stop(game)

        def steal(save):
            save["inventory"]["items"][19] = 255
            save["own"]["stolen"] = [0x12, 0]
        self.edit_record("Alpha", steal)
        self.assert_count(self.play("home"), 1, 15)


class Guests(PlayerSaves):
    """Two players without an account, who are in the game together."""
    security = ("tls=0", "profiles=0")
    test_new_computer = test_edited_file = test_missed_song_and_moon = test_rewards = test_missed_bottles = None

    def wait_count(self, game, bottles, hearts, base):
        end = time.monotonic() + 15
        while True:
            own = self.own(game)
            count = (self.bottles(own) - base[0], self.hearts(own) - base[1])
            if count == (bottles, hearts):
                break
            self.assertLess(time.monotonic(), end, count)
            time.sleep(0.5)

    def reconnect(self, games):
        """The connection is lost, and all come back."""
        counts = [read_game_log(str(game.home)).count("The room's save cleared") for game in games]
        self.stop_server()
        time.sleep(1)
        self.start_server()
        for game, count in zip(games, counts):
            self.wait(game, "The room's save cleared", count + 1)
        time.sleep(2)

    def test_together(self):
        """Both get each reward once, also when the connection is lost between an item and its flag."""
        root = self.state.parent
        games = []
        for index, name in enumerate(("Alpha", "Beta")):
            folder = root / name
            prepare_home(str(REPO), str(REPO / "2ship2harkinian.json"), str(folder), name, self.port, SOUTH_ENTRANCE,
                         extra_cvars=dict(FlagSync=1, QuestSync=1, StorySync=1, DebugQuestTest=1))
            game = SimpleNamespace(home=folder, commands=folder / "mmonline_test_commands.txt", index=index)
            with (root / (name + ".out")).open("w") as out:
                game.process = start_game(SimpleNamespace(game=GAME, headless=True), str(folder), dict(os.environ), out,
                                          index)
            self.addCleanup(self.stop, game)
            games.append(game)
        for game in games:
            self.wait(game, "The room's save cleared")
        time.sleep(3)
        alpha, beta = games
        base = [(self.bottles(own), self.hearts(own)) for own in map(self.own, games)]

        def both(bottles, hearts):
            for game, start in zip(games, base):
                self.wait_count(game, bottles, hearts, start)

        self.reconnect(games)
        both(0, 0)
        # The mayor's Heart Piece, and the connection is lost before its flag.
        giver, item, event = REWARDS[2]
        self.run_commands(alpha, "reward %d %d 0" % (giver, item))
        both(0, 1)
        self.reconnect(games)
        self.run_commands(alpha, "flag %d 1" % event)
        time.sleep(2)
        self.reconnect(games)
        both(0, 1)
        # Both of Anju's grandmother, one from each player.
        self.run_commands(alpha, "reward %d %d %d" % REWARDS[3])
        both(0, 2)
        time.sleep(1)
        self.run_commands(beta, "reward %d %d %d" % REWARDS[4])
        both(0, 3)
        # What one player buys stays for the others too.
        self.run_commands(alpha, *("flag %d 1" % event for event in SOLD))
        time.sleep(2)
        self.assertEqual([self.own(alpha)["events"][event >> 8] & event & 0xFF for event in SOLD],
                         [event & 0xFF for event in SOLD])
        self.assertEqual([self.own(beta)["events"][event >> 8] & event & 0xFF for event in SOLD], [0, 0])
        self.reconnect(games)
        both(0, 3)


if __name__ == "__main__":
    unittest.main(verbosity=2)

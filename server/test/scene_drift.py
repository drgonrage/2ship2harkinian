"""Plays a scene in two games and finds where they drift apart.

The second player turns every text at once, and the first one reads slowly. So whatever can drift apart does.
Run it with `mmo_proxy_test.py --case scenes`. To test another scene, add it to SCENES.
"""

import json
import math
import os
import signal
import subprocess
import tempfile
import time
from collections import namedtuple
from concurrent.futures import ThreadPoolExecutor

NORTH_CLOCK_TOWN = 0x6B << 9
SOUTH_CLOCK_TOWN, CLOCK_TOWN_ENTRANCE = 0x6F, 0xD800
NPC = 4
BOMBER_JIM = 0x27E

# Two games are never closer than the way of a packet and one line of the log.
TEXT_APART_MS = 1500
PLACE_APART = 100
# A character that is somewhere else for a moment is one that catches up.
PLACE_APART_MS = 3000

# clock:    the day and the time when both players arrive
# setup:    commands for both games before they arrive
# start:    the room and the position to start at, for a room that has no entrance
# begin:    for a scene that somebody starts: commands, and seconds to wait. "both" is for both players,
#           "only 0" and "only 1" for one of them, and a "/" command for the server
# by:       the player who begins, 0 or 1. The first one runs the characters and reads slowly
# talk:     only the player who begins has the texts, and the other one looks on
# done:     one of these texts has to appear in both games. A scene that never gets there does not pass
# gives:    flags that both players have to have in the end
# own:      texts that every player reads alone
# bottles:  how many each player gets
# passers:  characters who only walk by. They can stand still for one player for a while, so they are only a note
# walks:    a character who has to go on in both games, more than 200 units
# skips:    with the options that skip cutscenes. They replace some scenes with a text of their own
# again:    play it once before, then the Song of Time, and look at it in the next cycle
# shares:   False plays it without shared scenes. Then the test has to find something
Scene = namedtuple("Scene", "name entrance clock setup start begin by talk done gives own bottles passers "
                            "seconds skips again shares walks",
                   defaults=((), None, (), 0, False, (), (), (), 0, (), 60, False, False, True, 0))


def by_both(scene):
    """The same talk, begun by the first and by the second player."""
    return tuple(scene._replace(name="%s, by the %s player" % (scene.name, who), by=by)
                 for by, who in enumerate(("first", "second")))


def flags(*events):
    return tuple("flag 0x%X 1" % event for event in events)


def talk_to(actor, distance):
    return "to %d %d" % (actor, distance), 1, "press 0x8000 3"


ANJU, KAFEI, SHOPKEEPER = 0x202, 0x159, 0x1C4
POSTMAN, SAKON, SCRUB, ROSA, MAYOR, BOMBER, DOG = 0x1D5, 0x237, 0x1BD, 0x27B, 0x26F, 0x280, 0x9C
SOUTH_TOWN, WEST_TOWN, MAYORS_OFFICE, GREAT_FAIRY, MILK_BAR = 0x6C << 9, 0x6A << 9, 1 << 4, 0x23 << 9, 0x12 << 9
SCRUB_IS_HERE, HAD_MAYORS_MEETING, TALKED_IN_BAR = 0x4904, 0x3C08, 0x5908
INN, LAUNDRY_POOL, EAST_CLOCK_TOWN, CURIOSITY_SHOP = 0x5E << 9, 0x6D << 9, 0x69 << 9, 0x07 << 9 | 1 << 4
ROMANIS_THANKS = 0x32 << 9 | 6 << 4
PENDANT = 0x30
# WEEKEVENTREG_*, as byte << 8 | bit
PROMISED_MEETING, HAD_MEETING, HAS_PENDANT = 0x3208, 0x3220, 0x3280
DELIVERED_PENDANT, LETTER_ARRIVES, BELL, ENTRUSTED, ESCAPED, REUNITED = 0x3301, 0x3302, 0x3304, 0x3308, 0x3320, 0x3340
PRIORITY_MAIL = 0x5010
DEFENDED_RANCH, RANCH_BOTTLE = 0x1601, 0x1602
# From the door of the inn's second floor into Anju's room.
TO_HER_ROOM = ("both", "pos -235 210 -90", "yaw -16384", 0.8, "press 0x8000 3")

REVEAL = Scene("Kafei shows who he is", CURIOSITY_SHOP, "2 16:30", setup=flags(0x1C08, LETTER_ARRIVES, 0x5B04),
               begin=talk_to(KAFEI, 45), talk=True, gives=(ENTRUSTED,), own=(0xAB,), seconds=100)
REUNION = Scene("the reunion", INN | 1 << 4, "3 4:15", setup=flags(ENTRUSTED, ESCAPED, DELIVERED_PENDANT),
                begin=TO_HER_ROOM, gives=(REUNITED,), own=(0x85, 0x4B, 0x2955), seconds=110)
THANKS = Scene("Romani's thanks", ROMANIS_THANKS, "1 5:16", setup=flags(DEFENDED_RANCH), done=(0x3334,),
               gives=(RANCH_BOTTLE,), bottles=1, seconds=80)

SCENES = (
    # When Sakon gets away she says 2A32, and that takes a while.
    Scene("the robbery", NORTH_CLOCK_TOWN, "1 0:02", done=(0x2A32, 0x2A33), passers=(BOMBER_JIM,), seconds=80),
    Scene("the robbery, not shared", NORTH_CLOCK_TOWN, "1 0:02", done=(0x2A31,), shares=False),
    # RECOVERED_STOLEN_BOMB_BAG, and she gives the Blast Mask.
    Scene("her thanks", NORTH_CLOCK_TOWN | 7 << 4, "1 0:02", setup=flags(0x2108), done=(0x2A36,), own=(0x8D,),
          passers=(BOMBER_JIM,)),
    # The quest of Anju and Kafei, in its order.
    *by_both(Scene("Kafei, the midnight meeting", INN, "1 0:03", setup=flags(PROMISED_MEETING),
                   start=(1, (-200.0, 0.0, -100.0)), begin=talk_to(ANJU, 40), talk=True, gives=(HAD_MEETING,))),
    Scene("Kafei, the bell", LAUNDRY_POOL, "2 9:00", setup=flags(LETTER_ARRIVES), start=(0, (-2000.0, -120.0, 250.0)),
          begin=flags(BELL), seconds=30),
    Scene("Kafei, the letter from the postman", LAUNDRY_POOL, "2 15:00",
          setup=flags(LETTER_ARRIVES, 0x5B04, 0x5A08, 0x1C08), seconds=45),
    *by_both(REVEAL),
    *by_both(REVEAL._replace(name=REVEAL.name + ", skipped", skips=True)),
    *by_both(Scene("Kafei, the pendant for Anju", INN, "2 18:00",
                   setup=flags(ENTRUSTED, HAS_PENDANT, PROMISED_MEETING, HAD_MEETING) + ("item %d" % PENDANT,),
                   begin=("hold %d" % PENDANT,) + talk_to(ANJU, 70), talk=True, gives=(DELIVERED_PENDANT,))),
    *by_both(Scene("Kafei, the mask and the priority mail", CURIOSITY_SHOP, "3 13:10", setup=flags(ENTRUSTED),
                   begin=talk_to(SHOPKEEPER, 60), talk=True, gives=(PRIORITY_MAIL,), seconds=75)),
    # What Tatl says about the last day is for each player.
    Scene("Kafei runs through the town", EAST_CLOCK_TOWN, "3 3:55", setup=flags(ENTRUSTED, ESCAPED, DELIVERED_PENDANT),
          own=(0x101, 0x55B, 0x55C, 0x55D), seconds=45),
    REUNION._replace(name="Kafei, the reunion"),
    REUNION._replace(name="Kafei, the reunion, skipped", skips=True),
    # Everybody gets the bottle, and only one, also when both games give it at the same time.
    THANKS,
    THANKS._replace(name="Romani's thanks, not shared", shares=False),
    THANKS._replace(name="Romani's thanks, with the bottle from another cycle", bottles=0,
                    setup=flags(DEFENDED_RANCH, RANCH_BOTTLE), gives=()),
    # Everything about them starts again in the next cycle, and so do the cutscenes.
    REVEAL._replace(name=REVEAL.name + ", in the next cycle", again=True),
    REUNION._replace(name="Kafei, the reunion, in the next cycle", again=True),
    # The rest of Clock Town.
    *by_both(Scene("the Rosa Sisters", WEST_TOWN, "1 20:00", setup=("item 67",),
                   begin=("mask 14", "to 635 60", 1.5, "press 0x4000 300"), gives=(0x4B80, 0x4D04), own=(0x0C,),
                   passers=(BOMBER,), seconds=80)),
    Scene("the mayor, the meeting", MAYORS_OFFICE, "1 11:00", gives=(HAD_MAYORS_MEETING,), seconds=90),
    Scene("Great Fairy, the mask, in the next cycle", GREAT_FAIRY, "1 10:00", setup=flags(0x0880) + ("item 50",),
          begin=("both", "to 339 200"), seconds=110, again=True),
    *(Scene("Great Fairy %d" % number, GREAT_FAIRY | number << 4, "1 10:00", setup=("fairies", "item 50"),
            begin=("both", "to 339 200"), seconds=110) for number in (1, 2, 3, 4)),
    *by_both(Scene("the scrub flies to his flower", SOUTH_TOWN, "1 10:00", begin=("to %d 60" % SCRUB,),
                   gives=(SCRUB_IS_HERE,), passers=(DOG,), talk=True)),
    # Both press A in the same moment. It is one talk, with the answer of the first player.
    Scene("the mayor, asked by both", MAYORS_OFFICE, "1 11:00", setup=flags(HAD_MAYORS_MEETING),
          begin=("both",) + talk_to(MAYOR, 80), done=(0x2ABC,)),
    Scene("the postman, asked by both", MILK_BAR, "3 18:30", setup=("posted",),
          begin=("/settime 3 19:27", 9, "both") + talk_to(POSTMAN, 60), done=(0x27AD,), gives=(TALKED_IN_BAR,)),
    # The message of the Room Key is for each player, and she goes on after it.
    Scene("Anju, one says no", INN, "1 14:30", done=(0x28A9,), own=(0xA0, 0x28AD),
          begin=("both", "to %d 60" % ANJU, 4, "press 0x8000 3", 0.4, "only 1", "stick 0 -80 700", 3)),
    Scene("Anju, the first one says no", INN, "1 14:30", done=(0x28A3,),
          begin=("both", "to %d 60" % ANJU, 4, "press 0x8000 3", 0.4, "only 0", "stick 0 -80 700", 3)),
    # The clock goes on while the first player talks, and so do the characters with a schedule.
    *(Scene("%s walks during a talk" % name, entrance, before, setup=setup, talk=True, walks=walker, passers=(DOG,),
            begin=("only 0", "read 0", "to %d 70" % partner, 4, "press 0x8000 3", 1.5, "/settime " + clock, 12, "read 6"))
      for name, walker, entrance, before, clock, setup, partner in (
          ("the postman", POSTMAN, SOUTH_TOWN, "1 9:00", "1 9:36", flags(SCRUB_IS_HERE), SCRUB),
          ("Kafei", KAFEI, SOUTH_TOWN, "1 6:00", "1 6:03", flags(SCRUB_IS_HERE), SCRUB),
          ("Sakon", SAKON, WEST_TOWN, "2 23:00", "2 0:02", (), ROSA))),
)


def read_marks(log):
    """Rows of time, text, page and cutscene, one for each change."""
    return [json.loads(line.split("Quest mark ", 1)[1]) for line in log.splitlines() if "Quest mark [" in line]


def read_states(log):
    return [json.loads(line.split("Quest state ", 1)[1]) for line in log.splitlines() if "Quest state {" in line]


def find_way(states_, actor, start, end):
    """How far a character went while a text of a character was open for the first player."""
    way, last = 0.0, None
    for state in states_:
        place = next((entry[3] for entry in state["actors"] if entry[0] == actor), None)
        if start <= state["ms"] <= end and place and last:
            step = math.dist(place[:3], last[:3])
            way += step if step < 300 else 0  # not the jump of the clock
        last = place
    return way


def find_pages(marks, start, end):
    """When the player saw what, in this order: [text, how many times before, page, time]. The page "end" is
    the moment when the text closes."""
    rows, seen = [], {}
    text, page = 0, 0
    for ms, new_text, place, _ in marks:
        if not start <= ms <= end:
            continue
        if text and new_text != text:
            rows.append([text, seen[text], "end", ms])
        if new_text and new_text != text:
            seen[new_text] = seen.get(new_text, -1) + 1
            page = 0
        if new_text and place < 0:
            page += 1
            rows.append([new_text, seen[new_text], page, ms])
        text = new_text
    return rows


def compare_texts(first, second, own=(), talk=False):
    """What is wrong with the texts of two players, from find_pages()."""
    ours, theirs = ({tuple(row[:3]): row[3] for row in rows} for rows in (first, second))
    problems = []
    # After a text that everybody reads alone, one of them is behind by that much until the next step.
    behind = 0
    for key in sorted(set(ours) | set(theirs), key=lambda key: ours.get(key, theirs.get(key))):
        text, _, page = key
        name = "the end of text %X" % text if page == "end" else "page %d of text %X" % (page, text)
        if key not in ours or key not in theirs:
            if text not in own and not talk:
                problems.append("%s only for the %s player" % (name, "first" if key in ours else "second"))
            continue
        apart = ours[key] - theirs[key]
        if text in own:
            behind = apart
        elif min(abs(apart), abs(apart - behind)) > TEXT_APART_MS:
            problems.append("%s is %.1f s apart" % (name, abs(apart) / 1000))
    return problems


def characters(state):
    """The visible characters without the players, by their number and variant."""
    found = {}
    for row in state["actors"]:
        if row[2] == NPC and row[0] and row[4]:
            found.setdefault((row[0], row[1]), []).append(row[3])
    return found


def compare_characters(first, second, start, end, passers=()):
    """Who is not at the same place for longer, from two lists of states: the problems, and the notes about passers."""
    since, worst, problems = {}, {}, {}
    second = [state for state in second if start <= state["ms"] <= end]
    for state in first:
        if not start <= state["ms"] <= end or not second:
            continue
        other = min(second, key=lambda row: abs(row["ms"] - state["ms"]))
        if other["scene"] != state["scene"] or other["room"] != state["room"] or abs(other["ms"] - state["ms"]) > 600:
            since.clear()
            continue
        here, there = characters(state), characters(other)
        for key in set(here) | set(there) | set(since):
            ours, theirs = here.get(key, []), there.get(key, [])
            if len(ours) != len(theirs):
                apart = -1  # not there in one game
            else:
                apart = max((min(math.hypot(a[0] - b[0], a[2] - b[2]) for b in theirs) for a in ours), default=0)
            if 0 <= apart <= PLACE_APART:
                since.pop(key, None)
                worst.pop(key, None)
                continue
            since.setdefault(key, state["ms"])
            worst[key] = max(worst.get(key, apart), apart)
            lasts = state["ms"] - since[key]
            if lasts >= PLACE_APART_MS and lasts >= problems.get(key, (0,))[0]:
                problems[key] = (lasts, worst[key])
    rows = [(actor, "character %X:%X is %s for %.1f s" % (
        actor, variant & 0xFFFF, "%d apart" % apart if apart >= 0 else "in one game only", lasts / 1000))
        for (actor, variant), (lasts, apart) in sorted(problems.items())]
    return [text for actor, text in rows if actor not in passers], [text for actor, text in rows if actor in passers]


def changes(before, after):
    """The flags of the quests, the switches and the trade items that are new since the start."""
    found = set()
    for byte, (old, new) in enumerate(zip(bytes.fromhex(before["events"]), bytes.fromhex(after["events"]))):
        found.update(("flag %d 0x%02X" % (byte, 1 << bit), bool(new & 1 << bit)) for bit in range(8)
                     if (old ^ new) & 1 << bit)
    for index, (old, new) in enumerate(zip(before["switches"], after["switches"])):
        found.update(("switch %d" % (index * 32 + bit), bool(new & 1 << bit)) for bit in range(32)
                     if (old ^ new) & 1 << bit)
    found.update(("trade item %d" % slot, new) for slot, (old, new) in enumerate(zip(before["trade"], after["trade"]))
                 if old != new)
    return found


def compare_flags(first, second):
    """What only one of the players has, from two pairs of a state before and one after the scene."""
    ours, theirs = changes(*first), changes(*second)
    return ["%s only for the %s player" % (what, who)
            for who, rows in (("first", ours - theirs), ("second", theirs - ours)) for what, _ in sorted(rows, key=str)]


def is_free(state):
    return not state["text"][0] and state["cs"][0] == -1


def play(args, tools, number, scene):
    """Plays one scene and returns its checks."""
    port = args.server_port + 600 + number
    root = tempfile.mkdtemp(prefix="mmo_scene_")
    with open(os.path.join(root, "state.json"), "w") as file:
        json.dump({"version": 1, "rooms": {"default": {"visited": True, "day": 1, "time": 0x8000}}}, file)
    server = subprocess.Popen([args.server, "tls=0", "profiles=0", "--port", str(port), "--state",
                               os.path.join(root, "state.json")], stdin=subprocess.PIPE,
                              stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    homes = [os.path.join(root, who) for who in ("alpha", "beta")]
    games = []

    def states(index):
        return read_states(tools.read_game_log(homes[index]))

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

    def quiet(seconds):
        """Nobody has had a text or a cutscene for so long."""
        now = time.time() * 1000
        return all(is_free(state) for index in (0, 1) for state in states(index) if now - state["ms"] < seconds * 1000)

    def has(index, event):
        return bool(bytes.fromhex(states(index)[-1]["events"])[event >> 8] & event & 0xFF)

    room, place = scene.start or (0, (0.0, 0.0, 0.0))
    try:
        for home, who in zip(homes, ("Alpha", "Beta")):
            entrance = scene.entrance if scene.start else CLOCK_TOWN_ENTRANCE
            tools.prepare_home(args.repo, args.template, home, who, port, entrance, place, {"DebugQuestTest": 1}, room)
            config_path = os.path.join(home, "2ship2harkinian.json")
            with open(config_path) as file:
                config = json.load(file)
            for option in ("SkipStoryCutscenes", "SkipMiscInteractions"):
                config["CVars"]["gEnhancements"]["Cutscenes"][option] = int(scene.skips)
            with open(config_path, "w") as file:
                json.dump(config, file)
            with open(home + ".out", "w") as log:
                games.append(tools.start_game(args, home, os.environ, log, len(games)))
            time.sleep(2)
        if not until(lambda: states(0)[-1] and states(1)[-1], 60):
            return [(False, scene.name + ": both games start")]
        time.sleep(4)

        def begin(speeds):
            """Brings both players to the scene and starts it. Returns the states before it, and the time."""
            server.stdin.write(("/settime %s\n" % scene.clock).encode())
            server.stdin.flush()
            time.sleep(1.5)
            for index in (0, 1):
                tell(index, *scene.setup)
                if not scene.shares:
                    tell(index, "unshare")
            time.sleep(1)
            before = [states(index)[-1] for index in (0, 1)]
            start = time.time() * 1000
            for index in (0, 1):
                tell(index, "read %d" % speeds[index])
                if not scene.start:
                    tell(index, "warp %d" % scene.entrance)
            if scene.begin:
                time.sleep(5)
                until(lambda: quiet(1), 15)
                start = time.time() * 1000
                who = (scene.by,)
                for step in scene.begin:
                    if step == "both":
                        who = (0, 1)
                    elif step in ("only 0", "only 1"):
                        who = (int(step[-1]),)
                    elif isinstance(step, str) and step.startswith("/"):
                        server.stdin.write((step + "\n").encode())
                        server.stdin.flush()
                    elif isinstance(step, str):
                        for index in who:
                            tell(index, step)
                    else:
                        time.sleep(step)
            return before, start

        def is_over():
            pages = [find_pages(read_marks(tools.read_game_log(home)), start, math.inf) for home in homes]
            return ((not scene.done or all(any(row[0] in scene.done for row in rows) for rows in pages)) and
                    all(has(index, event) for index in (0, 1) for event in scene.gives) and quiet(4))

        if scene.again:
            before, start = begin((6, 6))
            if not until(is_over, scene.seconds):
                return [(False, scene.name + ": it ends in the first cycle")]
            # Not where the scene was: the characters there want to talk.
            for index in (0, 1):
                tell(index, "warp %d" % CLOCK_TOWN_ENTRANCE)
            until(lambda: states(0)[-1]["scene"] == states(1)[-1]["scene"] == SOUTH_CLOCK_TOWN, 15)
            until(lambda: quiet(2), 10)
            tell(0, "song 0")

            def is_new(index):
                now = states(index)[-1]
                return (now["day"] == 1 and now["scene"] == SOUTH_CLOCK_TOWN and
                        not any(has(index, event) for event in scene.gives))

            if not until(lambda: is_new(0) and is_new(1), 40):
                return [(False, scene.name + ": the next cycle starts")]
            until(lambda: quiet(3), 20)
            for index in (0, 1):
                tell(index, "human")
        before, start = begin((30 if scene.again else 60, 6))
        ended = until(is_over, scene.seconds)
        end = time.time() * 1000
        logs = [tools.read_game_log(home) for home in homes]
        rows = [read_states(log) for log in logs]
        pages = [find_pages(read_marks(log), start, end) for log in logs]
        apart, notes = compare_characters(*rows, start, end, scene.passers)
        problems = (compare_texts(*pages, own=scene.own, talk=scene.talk) + apart +
                    compare_flags(*((old, new[-1]) for old, new in zip(before, rows))))
        if scene.walks:
            texts_open = [ms for ms, text, _, _ in read_marks(logs[0]) if text and start <= ms <= end]
            for who, states_ in zip(("first", "second"), rows):
                way = find_way(states_, scene.walks, min(texts_open, default=end), max(texts_open, default=end) + 11000)
                if way < 200:
                    problems.append("character %X only goes %d units for the %s player" % (scene.walks, way, who))
        wrong = []
        for who, old, new in zip(("first", "second"), before, rows):
            bottles = new[-1]["bottles"] - old["bottles"]
            if bottles != scene.bottles:
                wrong.append("the %s player got %d bottles, not %d" % (who, bottles, scene.bottles))
        if not ended:
            problems.append("it does not end within %d s (text and cutscene %s)" % (
                scene.seconds, [(state[-1]["text"], state[-1]["cs"][0]) for state in rows]))
            problems.extend("flag %d 0x%02X is missing for the %s player" % (event >> 8, event & 0xFF, who)
                            for index, who in enumerate(("first", "second")) for event in scene.gives
                            if not has(index, event))
        texts = ["texts of the %s player: %s" % (
            who, " ".join("%X" % text for text in dict.fromkeys(row[0] for row in found)))
                 for who, found in zip(("first", "second"), pages)]
        checks = []
        if any(game.poll() is not None for game in games):
            checks.append((False, scene.name + ": no game closes"))
        if scene.bottles or wrong:
            checks.append((not wrong, "%s: %s" % (scene.name, "; ".join(wrong) or "each player gets one bottle")))
        if scene.shares:
            checks.append((not problems, "%s: %s (%s)" % (
                scene.name, "; ".join(problems) or "nothing drifts apart", "; ".join(texts + notes))))
        else:
            # Without the shared scene there has to be something, or the test sees nothing.
            checks.append((bool(problems), "%s: the test finds it (%s)" % (scene.name,
                                                                               "; ".join(problems) or "nothing")))
        return checks
    finally:
        for number_ in (signal.SIGTERM, signal.SIGKILL if os.name != "nt" else signal.SIGTERM):
            for game in games:
                tools.signal_game(game, number_)
            time.sleep(1)
        server.terminate()


def run_scenes(args, tools):
    chosen = [(number, scene) for number, scene in enumerate(SCENES)
              if not args.scene or args.scene.lower() in scene.name.lower()]
    with ThreadPoolExecutor(3) as pool:
        for checks in pool.map(lambda entry: play(args, tools, *entry), chosen):
            yield from checks

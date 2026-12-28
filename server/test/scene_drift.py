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
NPC = 4
BOMBER_JIM = 0x27E

# Two games are never closer than the way of a packet and one line of the log.
TEXT_APART_MS = 1500
PLACE_APART = 100
# A character that is somewhere else for a moment is one that catches up.
PLACE_APART_MS = 3000

# clock:    the day and the time when both players arrive
# setup:    commands for both games before they arrive
# begin:    commands for the first player, for a scene that somebody starts
# done:     one of these texts has to appear in both games. A scene that never gets there does not pass
# own:      texts that every player reads alone
# passers:  characters who only walk by. They can stand still for one player for a while, so they are only a note
# shares:   False plays it without shared scenes. Then the test has to find something.
Scene = namedtuple("Scene", "name entrance clock setup begin done own passers seconds shares",
                   defaults=((), (), (), (), (), 60, True))

SCENES = (
    # When Sakon gets away she says 2A32, and that takes a while.
    Scene("the robbery", NORTH_CLOCK_TOWN, "1 0:02", done=(0x2A32, 0x2A33),
          passers=(BOMBER_JIM,), seconds=80),
    Scene("the robbery, not shared", NORTH_CLOCK_TOWN, "1 0:02", done=(0x2A31,), shares=False),
    # RECOVERED_STOLEN_BOMB_BAG, and she gives the Blast Mask.
    Scene("her thanks", NORTH_CLOCK_TOWN | 7 << 4, "1 0:02", setup=("flag %d 1" % (33 << 8 | 0x08),), done=(0x2A36,),
          own=(0x8D,), passers=(BOMBER_JIM,)),
)


def read_marks(log):
    """Rows of time, text, page and cutscene, one for each change."""
    return [json.loads(line.split("Quest mark ", 1)[1]) for line in log.splitlines() if "Quest mark [" in line]


def read_states(log):
    return [json.loads(line.split("Quest state ", 1)[1]) for line in log.splitlines() if "Quest state {" in line]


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


def compare_texts(first, second, own=()):
    """What is wrong with the texts of two players, from find_pages()."""
    ours, theirs = ({tuple(row[:3]): row[3] for row in rows} for rows in (first, second))
    problems = []
    # After a text that everybody reads alone, one of them is behind by that much until the next step.
    behind = 0
    for key in sorted(set(ours) | set(theirs), key=lambda key: ours.get(key, theirs.get(key))):
        text, _, page = key
        name = "the end of text %X" % text if page == "end" else "page %d of text %X" % (page, text)
        if key not in ours or key not in theirs:
            if text not in own:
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

    try:
        for home, who in zip(homes, ("Alpha", "Beta")):
            tools.prepare_home(args.repo, args.template, home, who, port, 0xD800, (0.0, 0.0, 0.0),
                               {"DebugQuestTest": 1})
            with open(home + ".out", "w") as log:
                games.append(tools.start_game(args, home, os.environ, log, len(games)))
            time.sleep(2)
        if not until(lambda: states(0)[-1] and states(1)[-1], 60):
            return [(False, scene.name + ": both games start")]
        time.sleep(4)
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
            tell(index, "read %d" % (60, 6)[index], "warp %d" % scene.entrance)
        if scene.begin:
            time.sleep(5)
            until(lambda: quiet(1), 15)
            start = time.time() * 1000
            tell(0, *scene.begin)

        def is_over():
            pages = [find_pages(read_marks(tools.read_game_log(home)), start, math.inf) for home in homes]
            return all(any(row[0] in scene.done for row in rows) for rows in pages) and quiet(4)

        ended = until(is_over, scene.seconds)
        end = time.time() * 1000
        logs = [tools.read_game_log(home) for home in homes]
        rows = [read_states(log) for log in logs]
        pages = [find_pages(read_marks(log), start, end) for log in logs]
        apart, notes = compare_characters(*rows, start, end, scene.passers)
        problems = (compare_texts(*pages, own=scene.own) + apart +
                    compare_flags(*((old, new[-1]) for old, new in zip(before, rows))))
        if not ended:
            problems.append("it does not end within %d s (text and cutscene %s)" % (
                scene.seconds, [(state[-1]["text"], state[-1]["cs"][0]) for state in rows]))
        texts = ["texts of the %s player: %s" % (
            who, " ".join("%X" % text for text in dict.fromkeys(row[0] for row in found)))
                 for who, found in zip(("first", "second"), pages)]
        checks = []
        if any(game.poll() is not None for game in games):
            checks.append((False, scene.name + ": no game closes"))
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
    with ThreadPoolExecutor(2) as pool:
        for checks in pool.map(lambda entry: play(args, tools, *entry), chosen):
            yield from checks

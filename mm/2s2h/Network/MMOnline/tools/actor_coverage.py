#!/usr/bin/env python3
"""Inventory actor profiles and explicit sync registrations, without changing any files.

Run with --list or --category PROP to inspect individual profiles. A registration
may handle only some variants. Actors without a registration can still use the
shared switches, items, story events and other game-specific hooks.
"""

import argparse
from collections import Counter, defaultdict
from pathlib import Path
import re


ONLINE = Path(__file__).resolve().parents[1]
SOURCE = ONLINE.parents[2] / "src"


def registrations():
    routes = defaultdict(set)
    sources = (
        ("NpcStateTable.c", r"\{\s*(ACTOR_\w+),\s*sizeof\(", "NPC state"),
        ("EnemyStateTable.c", r"HEAD\((ACTOR_\w+),", "enemy state"),
        ("EnemyStateTable.c", r"\{\s*(ACTOR_\w+),\s*offsetof\(", "prop hits"),
        ("KeatonGrass.cpp", r"OnActorInit, (ACTOR_EN_KUSA2),", "grass patch"),
    )
    for source, pattern, route in sources:
        for actor in re.findall(pattern, (ONLINE / source).read_text()):
            routes[actor].add(route)
    code = (ONLINE / "EnvironmentSync.cpp").read_text().split("Kind Classify(", 1)[1].split("\n}", 1)[0]
    for actor in re.findall(r"(?:->id ==|case) (ACTOR_\w+)", code):
        routes[actor].add("environment")
    for actor in re.findall(r"^    \{ (ACTOR_\w+),", (ONLINE / "EnvironmentSync.cpp").read_text(), re.M):
        routes[actor].add("removed by its switch")
    return routes


def profiles():
    pattern = re.compile(r"ActorProfile\s+\w+\s*=\s*\{([^}]+)\}")
    for source in sorted(SOURCE.rglob("*.c")):
        for body in pattern.findall(source.read_text()):
            actor = re.search(r"\bACTOR_\w+", body)
            category = re.search(r"\bACTORCAT_(\w+)", body)
            if not actor or not category:
                raise ValueError(f"Unrecognized profile in {source}")
            yield category[1], actor[0], source.name


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--category", type=str.upper, help="show profiles in one spawn category")
    parser.add_argument("--list", action="store_true", help="show all individual profiles")
    args = parser.parse_args()
    routes = registrations()
    counts, matched = Counter(), Counter()
    for category, actor, source in sorted(profiles()):
        if args.category and category != args.category:
            continue
        counts[category] += 1
        matched[category] += bool(routes[actor])
        if args.list or args.category:
            print(f"{category:12} {actor:30} {source:26} {', '.join(sorted(routes[actor])) or '-'}")
    if not counts:
        parser.error("no matching actor profiles")
    print("Category     Profiles   Explicit registrations")
    for category in counts:
        print(f"{category:12} {counts[category]:8}   {matched[category]:8}")
    print(f"{'Total':12} {sum(counts.values()):8}   {sum(matched.values()):8}")


if __name__ == "__main__":
    main()

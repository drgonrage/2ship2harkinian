#!/usr/bin/env python3
"""Prints the story flags (weekEventReg) that the game clears again.

Such a flag holds a game or a scene in progress, not something that has
happened, so each player keeps it (PROGRESS_EVENTS in WorldSync.cpp). The Song of
Time and the map select of the debug menu do not count: they clear everything.
The flags of HANDOVER_EVENTS are shared anyway and are left out.

Run it from anywhere:
    python3 mm/2s2h/Network/MMOnline/tools/find_local_events.py
"""

import collections
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
MM = os.path.normpath(os.path.join(HERE, "..", "..", "..", ".."))
RESETS = {"z_sram_NES.c", "select"}


def main():
    header = open(os.path.join(MM, "include", "z64save.h"), encoding="utf-8").read()
    flags = {}
    for match in re.finditer(r"#define (WEEKEVENTREG_\w+)\s+PACK_WEEKEVENTREG_FLAG\((\d+),\s*0x([0-9A-Fa-f]+)\)", header):
        flags[match.group(1)] = (int(match.group(2)), int(match.group(3), 16))

    clears = collections.defaultdict(set)
    for folder, _, files in os.walk(os.path.join(MM, "src")):
        for name in files:
            if not name.endswith(".c"):
                continue
            text = open(os.path.join(folder, name), encoding="utf-8", errors="replace").read()
            owner = os.path.basename(folder).removeprefix("ovl_") if "overlays" in folder else name
            for match in re.finditer(r"CLEAR_WEEKEVENTREG\((WEEKEVENTREG_\w+)\)", text):
                clears[match.group(1)].add(owner)

    sync = open(os.path.join(HERE, "..", "WorldSync.cpp"), encoding="utf-8").read()
    handover = set(re.findall(r"WEEKEVENTREG_\w+", sync.split("HANDOVER_EVENTS[] = {")[1].split("};")[0]))

    local = []
    for flag, owners in clears.items():
        owners = sorted(owners - RESETS)
        if owners and flag not in handover and flag in flags:
            local.append((flags[flag], flag, owners))
    for _, flag, owners in sorted(local):
        print("    %s, // %s" % (flag, ", ".join(owners)))


if __name__ == "__main__":
    main()

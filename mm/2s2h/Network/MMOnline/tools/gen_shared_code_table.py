#!/usr/bin/env python3
"""Writes ../SharedCodeTable.c: the functions and constant tables that the AI
state of a synced actor can point to.

Clients send the place in this list in place of an address, so that builds of
different compilers understand each other. Run it again after an actor that is
synced gets a new action function:  python3 gen_shared_code_table.py
"""
import collections
import pathlib
import re

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SRC = ROOT / "src"
OUT = HERE.parent / "SharedCodeTable.c"

# The update functions of a SkelAnime.
SKEL_ANIME = [
    "PlayerAnimation_Loop", "PlayerAnimation_Morph", "PlayerAnimation_Once", "SkelAnime_LoopFull",
    "SkelAnime_LoopPartial", "SkelAnime_Morph", "SkelAnime_MorphTaper", "SkelAnime_Once",
]

FUNCTION = re.compile(
    r"^(static\s+)?(?:(?:inline|const|struct)\s+)*\w+[\s*]+(\w+)\s*"
    r"\(([^;{}()]*(?:\([^()]*\)[^;{}()]*)*)\)\s*\{", re.M)
# The constant tables that CODE fields of NpcStateTable.c point to.
DATA = re.compile(r"^(static\s+)?(?:const\s+)?(MsgScript|EnTotoText)\s+(\w+)\[\w*\]\s*=\s*\{(.*?)^\};", re.M | re.S)
# EnToto points to a row of its table, so each row has an entry. A script always
# starts at the first byte.
ROW_SIZE = {"EnTotoText": 4}


def strip(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r'"(?:\\.|[^"\\\n])*"', '""', text)


def main():
    sources = {path: strip(path.read_text(errors="ignore")) for path in sorted(SRC.rglob("*.c"))}
    functions = collections.defaultdict(list)
    for path, text in sources.items():
        for match in FUNCTION.finditer(text):
            functions[match.group(2)].append((path, bool(match.group(1))))

    synced = set()
    for table in ("EnemyStateTable.c", "NpcStateTable.c"):
        synced.update(re.findall(r'#include "(overlays/actors/.*)\.h"', (HERE.parent / table).read_text()))

    # Name -> the file whose actors may use it, or None when more than one may.
    entries = {name: None for name in SKEL_ANIME}
    data = set()
    problems = []
    for name in sorted(synced):
        path = SRC / (name + ".c")
        text = sources[path]
        for match in re.finditer(r"\b([A-Za-z_]\w*)\b(?!\s*\()", text):
            used = match.group(1)
            for where, is_static in functions.get(used, ()):
                if is_static:
                    if where == path:
                        problems.append("%s: %s is static" % (path.name, used))
                elif where == path:
                    if used not in SKEL_ANIME:
                        entries[used] = path.stem
                else:
                    entries[used] = None
        for match in DATA.finditer(text):
            is_static, kind, table, body = match.groups()
            if is_static:
                problems.append("%s: %s is static" % (path.name, table))
            elif table in data:
                problems.append("%s: %s is there twice" % (path.name, table))
            data.add(table)
            rows = body.count("{") if kind in ROW_SIZE else 1
            for row in range(rows):
                entries["%s + %d" % (table, row * ROW_SIZE[kind]) if row else table] = path.stem

    # A variable that only has the name of a function.
    for name in [n for n in entries if n.split(" ")[0] not in data and len(functions[n]) != 1]:
        del entries[name]

    if problems:
        raise SystemExit("\n".join(sorted(set(problems))))

    groups = {stem: i + 1 for i, stem in enumerate(sorted({g for g in entries.values() if g}))}
    names = sorted(entries)
    # These have their real type from global.h.
    headers = "".join(strip(path.read_text(errors="ignore")) for path in sorted((ROOT / "include").rglob("*.h")))
    declared = set(re.findall(r"\b(\w+)\s*\(", headers))
    OUT.write_text("""// Made by tools/gen_shared_code_table.py. Do not edit.
#include "SharedCodeTable.h"

#include "global.h"

// Only the addresses are used, so the real types do not matter. The headers of the
// actors are left out on purpose.
%s

#define CODE(name, group) { #name, (const void*)(name), group }

const SharedCode gSharedCode[] = {
%s
};

const uint32_t gSharedCodeCount = sizeof(gSharedCode) / sizeof(gSharedCode[0]);
""" % ("\n".join("extern const unsigned char %s[];" % n if n in data else "void %s(void);" % n
                 for n in names if " " not in n and n not in declared),
       "\n".join("    CODE(%s, %d)," % (n, groups.get(entries[n], 0)) for n in names)))
    print(len(names), "entries,", len(data), "of them data,", len(groups), "files")


if __name__ == "__main__":
    main()

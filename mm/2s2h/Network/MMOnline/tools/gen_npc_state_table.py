#!/usr/bin/env python3
"""Writes ../NpcStateTable.c: where every NPC actor keeps its AI state.

The fields come from the actor headers and the offsets from the compiler. Run it
again after an actor struct changes:  python3 gen_npc_state_table.py
"""
import pathlib
import re

HERE = pathlib.Path(__file__).resolve().parent
OVERLAYS = HERE.parents[3] / "src/overlays/actors"
OUT = HERE.parent / "NpcStateTable.c"

# Kafei is a second Player struct, with the save and the camera in it.
EXCLUDED = {"ACTOR_EN_TEST3"}

DATA_TYPES = {
    "s8", "u8", "s16", "u16", "s32", "u32", "f32", "char", "Vec3f", "Vec3s", "Vec2s", "Color_RGB8", "Color_RGBAu32",
    "NpcInteractInfo", "EnNbAnimation", "TextState", "ObjUmAnimation",
}
CODE_TYPE = re.compile(r"\w*(Func\d*|MsgScriptCallback)$")
# Constant tables of the game, so the address is the same in every process.
CODE_POINTERS = {"MsgScript", "EnTotoText", "EnTest3SpeakData"}
# Handles that only mean something on one machine, the pose, which is synced on its
# own, and the shop cursor, which only the customer sees.
LOCAL_NAME = re.compile(r"slot|obj\w*ind|bankid|camid|cameraid|effect\w*ind|light|joint|morph|sfxid|drawcursor", re.I)
LOCAL_CALL = re.compile(
    r"(?:GetSlot|GetObjectSlot|Object_Spawn\w*|Object_LoadPersistent|GetCurrentSubCamId|CreateSubCamera|"
    r"LightContext_InsertLight|Effect_Add)\b")


# The pathing helper of three NPCs.
PATHING = [
    ("POINTER", "setupPathList"), ("SAME", "pathIndex"), ("POINTER", "points"), ("SAME", "count"),
    ("DATA", "curPointIndex"), ("DATA", "begPointIndex"), ("DATA", "endPointIndex"), ("DATA", "flags"),
    ("DATA", "prevFlags"), ("DATA", "curPoint"), ("DATA", "pointOffset"), ("DATA", "prevPoint"),
    ("DATA", "distSqToCurPointXZ"), ("DATA", "distSqToCurPoint"), ("DATA", "rotToCurPoint"),
    ("CODE", "computePointInfoFunc"), ("CODE", "updateActorInfoFunc"), ("CODE", "moveFunc"),
    ("CODE", "setNextPointFunc"),
]


def strip(text):
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def struct_body(header, name):
    match = re.search(r"typedef struct (?:%s )?\{((?:[^{}]|\{(?:[^{}]|\{[^{}]*\})*\})*)\}\s*%s;" % (name, name), header)
    return match.group(1) if match else None


def local_members(source):
    """Members that the actor fills with a handle of this machine."""
    names = set()
    for match in re.finditer(r"this->(\w+)(?:\[[^\]]*\])?\s*=(?!=)\s*([^;{}]*);", source):
        if LOCAL_CALL.search(match.group(2)):
            names.add(match.group(1))
    names.update(re.findall(r"Effect_Add\([^;]*&this->(\w+)", source))
    return names


def fields(header, name, local, prefix=""):
    out = []
    # The members of a union share one place, so the first one stands for all.
    body = re.sub(r"union\s*\{\s*(\w+)\s+(\w+);[^{}]*\}\s*(\w*)\s*;",
                  lambda m: "%s %s;" % (m.group(1), m.group(3) or m.group(2)), struct_body(header, name))
    body = re.sub(r"\{(?:[^{}]|\{[^{}]*\})*\}", "{}", body)
    first = True
    for line in body.split(";"):
        match = re.match(r"\s*((?:struct |const )*)(\w+)\s*(\**)\s*(\w+)\s*((?:\[[^\]]*\])*)\s*$", line)
        if not match:
            first = False
            continue
        _, kind, stars, member, _ = match.groups()
        base = first
        first = False
        if base and kind not in ("Actor", "PictoActor", "DynaPolyActor") and struct_body(header, kind):
            out += fields(header, kind, local, prefix + member + ".")
            continue
        path = prefix + member
        if stars:
            if kind == "Path":
                out.append(("PATH", path))
            elif kind in CODE_POINTERS:
                out.append(("CODE", path))
            else:
                out.append(("POINTER", path))
        elif kind == "ActorPathing":
            out += [(pathing, path + "." + part) for pathing, part in PATHING]
        elif CODE_TYPE.match(kind):
            out.append(("CODE", path))
        elif kind == "ColliderCylinder":
            out.append(("CYLINDER", path))
        elif kind in DATA_TYPES and not LOCAL_NAME.search(member) and member not in local:
            out.append(("DATA", path))
    return out


def main():
    includes, tables, layouts = [], [], []
    for source_path in sorted(OVERLAYS.glob("ovl_*/z_*.c")):
        source = source_path.read_text(errors="ignore")
        profile = re.search(r"/\*\*/ (ACTOR_\w+),\s*/\*\*/ ACTORCAT_NPC,.*?/\*\*/ sizeof\((\w+)\)", source, re.S)
        if not profile or profile.group(1) in EXCLUDED:
            continue
        actor_id, name = profile.groups()
        header = strip(source_path.with_suffix(".h").read_text())
        if name == "EnHy" or "EnHy " in header:
            header += strip((HERE.parents[3] / "include/z_en_hy_code.h").read_text())
        if struct_body(header, name) is None:
            print("no struct:", actor_id, name)
            continue
        found = fields(header, name, local_members(strip(source)))
        if not found:
            continue
        includes.append('#include "overlays/actors/%s/%s"' % (source_path.parent.name, source_path.with_suffix(".h").name))
        rows = ["    %s(%s, %s)," % (kind, name, member) for kind, member in found]
        tables.append("static const NpcStateField s%sFields[] = {\n%s\n};" % (name, "\n".join(rows)))
        layouts.append("    { %s, sizeof(%s), ARRAY_COUNT(s%sFields), s%sFields }," % (actor_id, name, name, name))

    OUT.write_text("""// Made by tools/gen_npc_state_table.py. Do not edit.
#include "NpcStateTable.h"

#include <stddef.h>

#include "global.h"
%s

#define FIELD(kind, type, member) { kind, offsetof(type, member), sizeof(((type*)0)->member) }
#define DATA(type, member) FIELD(NPC_FIELD_DATA, type, member)
#define CODE(type, member) FIELD(NPC_FIELD_CODE, type, member)
#define PATH(type, member) FIELD(NPC_FIELD_PATH, type, member)
#define POINTER(type, member) FIELD(NPC_FIELD_POINTER, type, member)
#define SAME(type, member) FIELD(NPC_FIELD_SAME, type, member)
#define CYLINDER(type, member) FIELD(NPC_FIELD_CYLINDER, type, member)

%s

static const NpcStateLayout sLayouts[] = {
%s
};

const NpcStateLayout* NpcStateTable_Find(s16 actorId, u32 instanceSize) {
    for (u32 i = 0; i < ARRAY_COUNT(sLayouts); i++) {
        if ((sLayouts[i].actorId == actorId) && (sLayouts[i].instanceSize == instanceSize)) {
            return &sLayouts[i];
        }
    }

    return NULL;
}
""" % ("\n".join(sorted(set(includes))), "\n\n".join(tables), "\n".join(layouts)))
    print(len(layouts), "NPCs,", sum(t.count("\n") - 1 for t in tables), "fields")


if __name__ == "__main__":
    main()

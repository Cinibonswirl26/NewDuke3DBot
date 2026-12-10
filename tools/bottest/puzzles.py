#!/usr/bin/env python3
"""Puzzle mechanisms on every map of a GRP, worked out from the map data.

Usage: python3 -I tools/bottest/puzzles.py DUKE3D.GRP [E3L2 ...] [--all]

A trigger fires a lotag (activateswitch, G_OperateActivators in sector.cpp):
  - a switch (sprite or wall) fires its lotag when used;
  - a MULTISWITCH (pictures 146-149) fires lotag + its position (0-3), then
    moves on one position, so one dial reaches four lotags, in order;
  - a TOUCHPLATE fires its lotag when walked on (hitag: how many times);
  - a door-tile wall with a lotag fires it when used.
Not listed as triggers (they are no puzzle step): a train's SE fires its hitag
and hitag + 1 as it arrives, a door's auto-close timer fires its sector's own
activators, shooting-gallery targets fire their lotag when a whole group is
down, and a destroyed reactor starts the master switches with its hitag.
A lotag operates every ACTIVATOR with it (toggles its sector: a door opens or
shuts), ACTIVATORLOCKED (locks or frees the sector), MASTERSWITCH (starts the
sector's effectors once), force-field walls and RESPAWN sprites.

Printed per map:
  dial      each MULTISWITCH: the lotag of each position and what it operates
  multi     each sector with activators of two or more lotags (a toggle puzzle:
            every firing of any of them flips the door), with each lotag's triggers
  orphan    activator lotags nothing in the map fires (dead, or fired some way
            this script does not know), with everything else that carries the
            same number as a lotag or hitag
With --all, maps with nothing to report are listed too.
"""
import collections
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mapinfo import DOOR_LOTAGS, parse_map, read_grp  # noqa: E402

ACTIVATOR, TOUCHPLATE, ACTIVATORLOCKED, MASTERSWITCH, RESPAWN, SE = 2, 3, 4, 8, 9, 1
MULTISWITCH = 146
# Base pictures of two-state switches (the picture after each is its other state).
SWITCHES = {130: "access", 132: "slotdoor", 134: "light", 136: "spacedoor", 138: "spacelight", 140: "frankenstine",
            162: "dip", 164: "dip2", 166: "tech", 168: "dip3", 170: "access2", 712: "light2", 860: "power1",
            862: "lock1", 864: "power2", 1111: "hand", 1122: "pull", 1142: "alien"}
DOORTILES = set(range(150, 160)) | {395, 447, 448, 449, 717, 781, 1102, 1144, 1169, 1178, 1179, 4391}


def switch_kind(pic):
    if MULTISWITCH <= pic <= MULTISWITCH + 3:
        return "dial"
    for base, name in SWITCHES.items():
        if pic in (base, base + 1):
            return name
    return None


def wall_sector(sectors, w):
    for i, s in enumerate(sectors):
        if s["wallptr"] <= w < s["wallptr"] + s["wallnum"]:
            return i
    return -1


def sect_name(sectors, s):
    lt = sectors[s]["lotag"] & 0x3FFF
    return "sect %d (%s)" % (s, DOOR_LOTAGS.get(lt, "lotag %d" % lt))


def report(name, buf, show_all):
    sectors, walls, sprites = parse_map(buf)
    triggers = collections.defaultdict(list)  # lotag -> descriptions
    dials = []
    for s in sprites:
        lo = s["lotag"] & 0xFFFF
        if lo in (0, 65535):
            continue
        k = switch_kind(s["picnum"])
        if k == "dial":
            dials.append(("spr %d sect %d" % (s["i"], s["sectnum"]), lo, s["picnum"] - MULTISWITCH))
            for p in range(4):
                triggers[lo + p].append("dial spr %d pos %d" % (s["i"], p))
        elif k:
            triggers[lo].append("%s spr %d sect %d" % (k, s["i"], s["sectnum"]))
        elif s["picnum"] == TOUCHPLATE:
            triggers[lo].append("touchplate sect %d%s" % (s["sectnum"], " x%d" % s["hitag"] if s["hitag"] else ""))
    for w, wl in enumerate(walls):
        lo = wl["lotag"] & 0xFFFF
        if lo in (0, 65535):
            continue
        k = switch_kind(wl["picnum"])
        if k == "dial":
            ws = wall_sector(sectors, w)
            dials.append(("wall %d sect %d" % (w, ws), lo, wl["picnum"] - MULTISWITCH))
            for p in range(4):
                triggers[lo + p].append("dial wall %d pos %d" % (w, p))
        elif k:
            triggers[lo].append("%s wall %d sect %d" % (k, w, wall_sector(sectors, w)))
        elif wl["picnum"] in DOORTILES:
            triggers[lo].append("doortile wall %d sect %d" % (w, wall_sector(sectors, w)))

    effects = collections.defaultdict(list)  # lotag -> what it operates
    by_sect = collections.defaultdict(set)   # sector -> activator lotags
    for s in sprites:
        lo = s["lotag"] & 0xFFFF
        if s["picnum"] == ACTIVATOR:
            effects[lo].append("%s%s" % (sect_name(sectors, s["sectnum"]), " hi %d" % s["hitag"] if s["hitag"] else ""))
            by_sect[s["sectnum"]].add(lo)
        elif s["picnum"] == ACTIVATORLOCKED:
            effects[lo].append("lock of %s" % sect_name(sectors, s["sectnum"]))
        elif s["picnum"] == MASTERSWITCH:
            effects[lo].append("masterswitch %s" % sect_name(sectors, s["sectnum"]))
        elif s["picnum"] == RESPAWN:
            effects[lo].append("respawn sect %d" % s["sectnum"])
        elif s["picnum"] == SE and s["hitag"] and s["lotag"] in (12, 21, 24, 25, 34):
            effects[s["hitag"] & 0xFFFF].append("SE%d sect %d" % (s["lotag"], s["sectnum"]))

    out = []
    for where, lo, pos in dials:
        out.append("  dial   %s at position %d:" % (where, pos))
        for p in range(4):
            out.append("           pos %d fires %d -> %s" % (p, lo + p, ", ".join(effects.get(lo + p, [])) or "nothing"))
    for sect in sorted(by_sect):
        if len(by_sect[sect]) < 2:
            continue
        out.append("  multi  %s has %d activator lotags:" % (sect_name(sectors, sect), len(by_sect[sect])))
        for lo in sorted(by_sect[sect]):
            out.append("           %d <- %s" % (lo, "; ".join(triggers.get(lo, [])) or "NO TRIGGER"))
    orphans = sorted(lo for lo in effects if lo not in triggers and any(not e.startswith("respawn") for e in effects[lo]))
    for lo in orphans:
        out.append("  orphan %d -> %s" % (lo, ", ".join(effects[lo])))
        # Anything else that carries the number: what may fire it some other way.
        other = collections.Counter()
        for s in sprites:
            if s["picnum"] in (ACTIVATOR, ACTIVATORLOCKED, MASTERSWITCH, RESPAWN, SE):
                continue
            if (s["lotag"] & 0xFFFF) == lo:
                other["spr pic %d lotag" % s["picnum"]] += 1
            if (s["hitag"] & 0xFFFF) == lo:
                other["spr pic %d hitag" % s["picnum"]] += 1
        for wl in walls:
            if (wl["lotag"] & 0xFFFF) == lo:
                other["wall pic %d lotag" % wl["picnum"]] += 1
            if (wl["hitag"] & 0xFFFF) == lo:
                other["wall pic %d hitag" % wl["picnum"]] += 1
        for sc in sectors:
            if (sc["hitag"] & 0xFFFF) == lo:
                other["sector lotag %d hitag" % (sc["lotag"] & 0x3FFF)] += 1
        if other:
            out.append("           same number on: %s" % ", ".join("%s x%d" % kv for kv in sorted(other.items())))
    if out or show_all:
        print("%s: %d dials, %d multi-activator sectors, %d orphan lotags" % (name, len(dials), sum(len(v) >= 2 for v in by_sect.values()), len(orphans)))
        for line in out:
            print(line)
    return len(dials), sum(len(v) >= 2 for v in by_sect.values()), len(orphans)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not args:
        sys.exit(__doc__)
    files = read_grp(args[0])
    want = {a.upper() for a in args[1:]}
    tot = [0, 0, 0]
    for fn in sorted(files):
        if not fn.endswith(".MAP") or not (fn[0] == "E" and fn[2] == "L"):
            continue
        name = fn[:-4]
        if want and name not in want:
            continue
        r = report(name, files[fn], "--all" in sys.argv)
        tot = [a + b for a, b in zip(tot, r)]
    print("total: %d dials, %d multi-activator sectors, %d orphan lotags" % tuple(tot))


if __name__ == "__main__":
    main()

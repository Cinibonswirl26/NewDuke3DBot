#!/usr/bin/env python3
"""Switch combinations (dip, tech and alien switches) on every map of a GRP.

Usage: python3 -I tools/bottest/dipswitch.py DUKE3D.GRP [E2L11 ...]

In sector.cpp (activateswitch), pressing a DIPSWITCH, TECHSWITCH or ALIENSWITCH
toggles it and fires its lotag only if every OTHER switch of those three kinds
with that lotag is in the state its hitag asks for (0: the base picture,
1: the picture after it). The pressed switch's own state does not count. So a
group with k switches out of place needs k presses (the last on one of them),
and with none out of place any single press fires it.

For each lotag shared by two or more such switches, this prints the switches
(sprite or wall, sector, state, wanted state), the presses needed from the map's
start, and what else uses the lotag (doors, activators, SE hitags), so you can
see what the combination opens.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mapinfo import parse_map, read_grp, sprite_desc  # noqa: E402

DIPSWITCH, TECHSWITCH, ALIENSWITCH = 162, 166, 1142
COMBO = (DIPSWITCH, TECHSWITCH, ALIENSWITCH)


def combo_state(pic):
    """(kind, state) for a combination switch picture, else None."""
    for base in COMBO:
        if pic == base:
            return base, 0
        if pic == base + 1:
            return base, 1
    return None


def wall_sector(sectors, w):
    for i, s in enumerate(sectors):
        if s["wallptr"] <= w < s["wallptr"] + s["wallnum"]:
            return i
    return -1


def maps_of(files, wanted):
    names = sorted(n for n in files if n.endswith(".MAP"))
    if wanted:
        want = {m.upper() + ".MAP" for m in wanted}
        names = [n for n in names if n in want]
    return names


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    files = read_grp(sys.argv[1])
    total = 0
    for name in maps_of(files, sys.argv[2:]):
        sectors, walls, sprites = parse_map(files[name])
        groups = {}
        for s in sprites:
            cs = combo_state(s["picnum"])
            if cs and s["lotag"]:
                groups.setdefault(s["lotag"], []).append(("sprite", s["i"], s["sectnum"], cs[1], s["hitag"]))
        for w, wl in enumerate(walls):
            cs = combo_state(wl["picnum"])
            if cs and wl["lotag"]:
                groups.setdefault(wl["lotag"], []).append(("wall", w, wall_sector(sectors, w), cs[1], wl["hitag"]))
        groups = {k: v for k, v in groups.items() if len(v) >= 2}
        if not groups:
            continue
        print("== %s" % name[:-4])
        for lotag in sorted(groups):
            g = groups[lotag]
            wrong = [m for m in g if m[3] != (1 if m[4] else 0)]
            presses = max(len(wrong), 1)
            total += 1
            print("  lotag %d: %d switches, %d out of place, %d presses from the start" % (lotag, len(g), len(wrong), presses))
            for kind, idx, sect, state, hitag in g:
                print("    %s %d in sector %d: state %d, wants %d%s" % (kind, idx, sect, state, 1 if hitag else 0,
                                                                     "" if state == (1 if hitag else 0) else "  <- press"))
            users = []
            for i, s in enumerate(sectors):
                if s["lotag"] and s["hitag"] == lotag:
                    users.append("sector %d (lotag %d)" % (i, s["lotag"]))
            for s in sprites:
                if combo_state(s["picnum"]):
                    continue
                # An SE's lotag is its type; its hitag is the channel.
                if (s["hitag"] if s["picnum"] == 1 else s["lotag"]) == lotag:
                    users.append("sprite %d %s in sector %d" % (s["i"], sprite_desc(s), s["sectnum"]))
            for w, wl in enumerate(walls):
                if wl["lotag"] == lotag and not combo_state(wl["picnum"]):
                    users.append("wall %d pic %d in sector %d" % (w, wl["picnum"], wall_sector(sectors, w)))
            print("    uses of lotag %d: %s" % (lotag, "; ".join(users[:12]) if users else "none"))
    print("%d combination groups" % total)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Floors and ceilings a switch moves between two states: SE31 / SE32 with an ACTIVATOR.

Usage: twostate.py GRP [MAP...] [--all]

Per map, the sectors whose SE31 (floor) or SE32 (ceiling) is run by an ACTIVATOR
or ACTIVATORLOCKED in the sector, grouped by the activator's lotag: the state
the map starts in, the other one, the headroom in each, and what fires the
lotag (switches and touchplates). Without --all only groups with a sector that
has standing headroom (48 units) in BOTH states are listed: those are no doors,
the nav graph is built in one state and is wrong in the other (E1L4's water
level, lotag 110).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mapinfo  # noqa: E402

ACTIVATOR, ACTIVATORLOCKED, TOUCHPLATE, SECTOREFFECTOR = 2, 4, 3, 1


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    show_all = "--all" in sys.argv
    grp = mapinfo.read_grp(args[0])
    maps = [m.upper() for m in args[1:]] or sorted(
        (n[:-4] for n in grp if n.endswith(".MAP") and n[0] == "E" and n[2] == "L"),
        key=lambda n: (int(n[1]), int(n[3:])))
    for m in maps:
        sectors, walls, sprites = mapinfo.parse_map(grp[m + ".MAP"])
        groups = {}
        for s in sprites:
            if s["picnum"] != SECTOREFFECTOR or s["lotag"] not in (31, 32):
                continue
            sn = s["sectnum"]
            acts = [a["lotag"] for a in sprites if a["sectnum"] == sn and a["picnum"] in (ACTIVATOR, ACTIVATORLOCKED)]
            if not acts:
                continue
            sec = sectors[sn]
            fl = [sec["floorz"], sec["floorz"]]
            ce = [sec["ceilingz"], sec["ceilingz"]]
            for e in sprites:
                if e["sectnum"] != sn or e["picnum"] != SECTOREFFECTOR:
                    continue
                if e["lotag"] == 31:
                    fl = [sec["floorz"], e["z"]] if e["ang"] == 1536 else [e["z"], sec["floorz"]]
                elif e["lotag"] == 32:
                    ce = [sec["ceilingz"], e["z"]] if e["ang"] == 1536 else [e["z"], sec["ceilingz"]]
            groups.setdefault(acts[0], {})[sn] = (fl, ce, sec["lotag"])
        for lotag in sorted(groups):
            g = groups[lotag]
            both = [sn for sn, (fl, ce, _) in g.items()
                    if fl[0] - ce[0] >= 48 * 256 and fl[1] - ce[1] >= 48 * 256 and (fl[0] != fl[1] or ce[0] != ce[1])]
            if not both and not show_all:
                continue
            fires = ["spr %d pic %d sect %d" % (i, s["picnum"], s["sectnum"]) for i, s in enumerate(sprites)
                     if s["lotag"] == lotag and s["picnum"] not in (ACTIVATOR, ACTIVATORLOCKED, SECTOREFFECTOR)
                     and (s["picnum"] != TOUCHPLATE or True)]
            fires += ["wall %d pic %d" % (i, w["picnum"]) for i, w in enumerate(walls) if w.get("lotag") == lotag]
            print("%s lotag %d: %d sectors, %d with standing room in both states; fired by: %s" % (
                m, lotag, len(g), len(both), ", ".join(fires[:6]) or "nothing found"))
            for sn in sorted(g):
                fl, ce, st = g[sn]
                print("   sect %d (lotag %d): floor %d -> %d (%+d units), ceiling %d -> %d, headroom %d -> %d" % (
                    sn, st, fl[0], fl[1], (fl[0] - fl[1]) // 256, ce[0], ce[1], (fl[0] - ce[0]) // 256, (fl[1] - ce[1]) // 256))


if __name__ == "__main__":
    main()

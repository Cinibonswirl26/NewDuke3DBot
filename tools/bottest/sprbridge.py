#!/usr/bin/env python3
"""Census of sprite walkways: blocking floor-aligned sprites well above their sector's floor.

usage: sprbridge.py DUKE3D.GRP [E2L7 ...] [--min 24]
A player stands on these (getzrange), so they are floors the map data does not show as sectors.
Prints, per map, how many there are and the sectors with the most.
"""
import collections
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mapinfo  # noqa: E402


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    minh = 24
    if "--min" in sys.argv:
        minh = int(sys.argv[sys.argv.index("--min") + 1])
        args = [a for a in args if a != str(minh)]
    grp = mapinfo.read_grp(args[0])
    maps = [m.upper() for m in args[1:]] or sorted(n[:-4] for n in grp if n.endswith(".MAP") and n[0] == "E")
    total = 0
    for m in maps:
        sectors, walls, sprites = mapinfo.parse_map(grp[m + ".MAP"])
        by = collections.Counter()
        for s in sprites:
            if not (s["cstat"] & 1) or (s["cstat"] & 48) != 32:
                continue
            if not 0 <= s["sectnum"] < len(sectors):
                continue
            rise = (sectors[s["sectnum"]]["floorz"] - s["z"]) >> 8
            if rise >= minh:
                by[s["sectnum"]] += 1
        n = sum(by.values())
        total += n
        if n:
            print("%-6s %4d sprites in %3d sectors; most: %s" % (m, n, len(by), ", ".join("%d (%d)" % kv for kv in by.most_common(5))))
    print("total", total)


if __name__ == "__main__":
    main()

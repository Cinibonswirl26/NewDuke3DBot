#!/usr/bin/env python3
"""List every sprite in the given sectors of a map, with its blocking flags.

usage: sectsprites.py DUKE3D.GRP MAP SECT [SECT...]

Shows position, z, picnum, cstat (and which of blocking 1, floor-aligned 32,
wall-aligned 16, one-sided 64 are set), size and tags: what a node above a
flat floor may be standing on (sprite bridges, ramps of floor sprites).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mapinfo import read_grp, parse_map  # noqa: E402


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        sys.exit(1)
    files = read_grp(sys.argv[1])
    sectors, walls, sprites = parse_map(files[sys.argv[2].upper() + ".MAP"])
    want = set(map(int, sys.argv[3:]))
    for i, s in enumerate(sprites):
        if s["sectnum"] not in want:
            continue
        c = s["cstat"]
        kind = "floor" if c & 32 else "wall" if c & 16 else "face"
        flags = "".join(f for b, f in ((1, "B"), (256, "H"), (64, "1"), (4096, "-")) if c & b)
        print("spr %4d sect %d pic %4d at %d %d z %d cstat %d %s %s size %dx%d lo %d hi %d"
              % (i, s["sectnum"], s["picnum"], s["x"], s["y"], s["z"], c, kind, flags or "-",
                 s["xrepeat"], s["yrepeat"], s["lotag"], s["hitag"]))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Rooms no bot went into, across a sweep (exploreRooms.unseen in the reports).

Usage: python3 -I tools/bottest/unseen.py SWEEP [SWEEP...] [--grp DUKE3D.GRP] [--top N]

Each report lists the 8 largest unvisited rooms of its map as [sector, % of
the map's explorable area]. Several sweeps (seeds) are pooled: a room counts
once per sweep that missed it. With --grp, each room's sector lotag is shown
(1 water surface, 2 underwater; doors and lifts as in mapinfo.py), so whole
classes of room (water, behind locked doors) stand out.
Run with python3 -I. Nothing is written.
"""
import collections
import importlib.util
import json
import os
import pathlib
import sys


def main():
    args = sys.argv[1:]
    grp = None
    top = 25
    if "--grp" in args:
        i = args.index("--grp")
        grp = args[i + 1]
        args = args[:i] + args[i + 2:]
    if "--top" in args:
        i = args.index("--top")
        top = int(args[i + 1])
        args = args[:i] + args[i + 2:]
    if not args or any(a.startswith("-") or not os.path.isdir(a) for a in args):
        print(__doc__)
        sys.exit(1)

    missed = collections.defaultdict(lambda: [0, 0.0])  # (map, sect) -> [sweeps, area % summed]
    rooms = {}  # map -> [visited % per sweep]
    for d in args:
        for f in sorted(pathlib.Path(d).glob("*.json")):
            try:
                rep = json.load(open(f))
            except ValueError:
                continue
            er = rep.get("exploreRooms", {})
            if "unseen" not in er:
                continue
            m = f.stem
            rooms.setdefault(m, []).append(er.get("coverage", 0.0))
            for sect, pct in er["unseen"]:
                e = missed[(m, sect)]
                e[0] += 1
                e[1] += pct

    lotag = {}
    if grp:
        spec = importlib.util.spec_from_file_location("mapinfo", os.path.join(os.path.dirname(os.path.abspath(__file__)), "mapinfo.py"))
        mi = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mi)
        files = mi.read_grp(grp)
        for m in sorted({k[0] for k in missed}):
            if m.upper() + ".MAP" not in files:
                continue
            sectors = mi.parse_map(files[m.upper() + ".MAP"])[0]
            for (mm, s) in missed:
                if mm == m and s < len(sectors):
                    lotag[(m, s)] = sectors[s]["lotag"]

    n = len(args)
    print("rooms visited %% by map (mean of %d sweeps), lowest first:" % n)
    low = sorted(rooms.items(), key=lambda kv: sum(kv[1]) / len(kv[1]))
    print("  " + ", ".join("%s %.0f" % (m, sum(v) / len(v)) for m, v in low[:15]))
    print("\nlargest unvisited rooms (area %% of the map, averaged over the %d sweeps):" % n)
    print("  %-6s %5s %6s %6s %s" % ("map", "sect", "area%", "missed", "lotag" if grp else ""))
    rows = sorted(missed.items(), key=lambda kv: -kv[1][1] / n)
    for (m, s), (cnt, pct) in rows[:top]:
        print("  %-6s %5d %6.1f %3d/%-2d %s" % (m, s, pct / n, cnt, n, lotag.get((m, s), "") if grp else ""))
    if grp:
        by = collections.Counter()
        for (m, s), (cnt, pct) in missed.items():
            lt = lotag.get((m, s))
            by["underwater" if lt == 2 else "water surface" if lt == 1 else "other"] += pct / n
        print("\nmissed area by kind (sum of %% of a map, over all maps): " + ", ".join("%s %.1f" % kv for kv in by.most_common()))


if __name__ == "__main__":
    main()

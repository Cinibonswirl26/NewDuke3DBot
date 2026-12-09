#!/usr/bin/env python3
"""STUCK events by the kind of sector their link goes through (door lotag).

Usage: doorstuck.py GRP DIR [DIR...] [--lotag N] [--maps E1L2,E2L5]

Prints, per sweep folder, STUCK events whose link sector (lsect) has each
sector lotag (low 14 bits), and with --lotag N the per-map counts and the
worst sectors of that lotag. "noSE" marks door sectors with no effector of
their own (ST23 without SE11, ST25 without SE15): Use on them does nothing.
"""
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mapinfo import parse_map, read_grp  # noqa: E402

DOOR_SE = {23: 11, 25: 15, 27: 20}


def main():
    args = sys.argv[1:]
    lotag = None
    maps = None
    if "--lotag" in args:
        i = args.index("--lotag")
        lotag = int(args[i + 1])
        del args[i:i + 2]
    if "--maps" in args:
        i = args.index("--maps")
        maps = set(args[i + 1].upper().split(","))
        del args[i:i + 2]
    grp, dirs = args[0], args[1:]
    files = read_grp(grp)
    info = {}
    for name, buf in files.items():
        if not re.match(r"E\dL\d+\.MAP$", name):
            continue
        secs, _, sprs = parse_map(buf)
        own = {}
        for s in sprs:
            if s["picnum"] == 1:
                own.setdefault(s["sectnum"], set()).add(s["lotag"] & 0xff)
        tags = []
        for i, sc in enumerate(secs):
            lt = sc["lotag"] & 0x3fff
            se = DOOR_SE.get(lt)
            tags.append((lt, se is not None and se not in own.get(i, ())))
        info[name[:-4]] = tags
    rx = re.compile(r"STUCK p\d+ .* lsect (-?\d+) ")
    for d in dirs:
        bylt, bymap, bysect = {}, {}, {}
        for log in sorted(glob.glob(os.path.join(d, "*.log"))):
            mp = os.path.basename(log)[:-4]
            if maps and mp not in maps:
                continue
            tags = info.get(mp, [])
            for line in open(log, errors="replace"):
                m = rx.search(line)
                if not m:
                    continue
                s = int(m.group(1))
                if s < 0 or s >= len(tags):
                    continue
                lt, nose = tags[s]
                if lt == 0:
                    continue
                key = "%d%s" % (lt, " noSE" if nose else "")
                bylt[key] = bylt.get(key, 0) + 1
                if lotag is not None and lt == lotag:
                    bymap[mp] = bymap.get(mp, 0) + 1
                    k = "%s %d%s" % (mp, s, " noSE" if nose else "")
                    bysect[k] = bysect.get(k, 0) + 1
        print("== %s" % d)
        print("  by link-sector lotag: " + ", ".join("%s: %d" % kv for kv in sorted(bylt.items(), key=lambda kv: -kv[1])))
        if lotag is not None:
            print("  lotag %d by map: " % lotag + ", ".join("%s %d" % kv for kv in sorted(bymap.items(), key=lambda kv: -kv[1])))
            print("  worst sectors: " + ", ".join("%s: %d" % kv for kv in sorted(bysect.items(), key=lambda kv: -kv[1])[:15]))


if __name__ == "__main__":
    main()

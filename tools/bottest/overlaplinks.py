#!/usr/bin/env python3
"""Links between sectors that are not joined by walls: overlapping rooms.

Usage: overlaplinks.py NAVDUMP [--hops N] [--examples K]

A walk, crouch, drop or jump link whose two sectors are more than N portal
steps apart (default 3) cannot be walked: on a map with rooms drawn over each
other (E3L10) it is a link from one room into the one drawn over it. Swim,
dive, surface, teleport, ride and jetpack links are left out.
"""
import collections
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import navquery  # noqa: E402


def main():
    args = sys.argv[1:]
    hops, examples = 3, 12
    if "--hops" in args:
        i = args.index("--hops")
        hops = int(args[i + 1])
        del args[i:i + 2]
    if "--examples" in args:
        i = args.index("--examples")
        examples = int(args[i + 1])
        del args[i:i + 2]
    d = navquery.Dump(args[0])
    near = {}

    def within(a):
        if a not in near:
            seen, edge = {a}, {a}
            for _ in range(hops):
                edge = {n for s in edge for n in d.neigh[s]} - seen
                seen |= edge
            near[a] = seen
        return near[a]

    bad = collections.Counter()
    ex = collections.defaultdict(list)
    for frm, links in d.out.items():
        a = d.nodes[frm]
        for l in links:
            if l["type"] > 3:
                continue
            b = d.nodes[l["to"]]
            if b["sect"] in within(a["sect"]) or a["sect"] in within(b["sect"]):
                continue
            key = (a["sect"], b["sect"], navquery.LINK_TYPES[l["type"]])
            bad[key] += 1
            if len(ex[key]) < 2:
                ex[key].append("%d (%d %d %d) -> %d (%d %d %d)" % (frm, a["x"], a["y"], a["z"], l["to"], b["x"], b["y"], b["z"]))
    print("%d links between sectors more than %d portals apart, %d sector pairs" % (sum(bad.values()), hops, len(bad)))
    for key, n in bad.most_common(examples):
        print("  sect %d -> %d %s x%d: %s" % (key[0], key[1], key[2], n, "; ".join(ex[key])))


if __name__ == "__main__":
    main()

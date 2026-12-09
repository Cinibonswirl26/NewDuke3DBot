#!/usr/bin/env python3
"""Explain why parts of a nav graph are cut off from the main component.

Usage: nav_boundary.py navdump.txt [top_n]
For the biggest non-main components, lists sector pairs where links cross the
boundary in only one direction, and sector pairs that touch but have no links.
"""
import sys
from collections import Counter, defaultdict

src = sys.argv[1]
top = int(sys.argv[2]) if len(sys.argv) > 2 else 5
sectors, nodes, links, walls = {}, {}, [], []
for line in open(src):
    p = line.split()
    if not p:
        continue
    t, v = p[0], [int(x) for x in p[1:]]
    if t == "S":
        sectors[v[0]] = v[1:]
    elif t == "N":
        nodes[v[0]] = v[1:]
    elif t == "L":
        links.append(v)

comp = {i: n[6] for i, n in nodes.items()}
main = {i for i, n in nodes.items() if n[5] == 0}
size = Counter(comp.values())
main_id = next(comp[i] for i in main) if main else None
print("nodes %d, main component %d nodes" % (len(nodes), len(main)))

out_main = Counter()   # (sectA, sectB) main->other
in_main = Counter()    # other->main
for a, b, typ, flags, cost, *_ in links:
    ia, ib = a in main, b in main
    if ia and not ib:
        out_main[(nodes[a][3], nodes[b][3])] += 1
    elif ib and not ia:
        in_main[(nodes[a][3], nodes[b][3])] += 1

def sdesc(s):
    lt, ht, fz, cz, pic, extra = sectors[s]
    return "s%d(lo %d hi %d f %d c %d h %d)" % (s, lt, ht, fz >> 8, cz >> 8, (fz - cz) >> 8)

for cid, cnt in size.most_common(top + 1):
    if cid == main_id:
        continue
    members = [i for i in nodes if comp[i] == cid]
    sects = Counter(nodes[i][3] for i in members)
    print("\ncomponent %d: %d nodes, sectors %s" % (cid, cnt, ", ".join("%d" % s for s, _ in sects.most_common(8))))
    for (sa, sb), c in out_main.items():
        if sb in sects:
            print("  main->comp only: %s -> %s (%d links)" % (sdesc(sa), sdesc(sb), c))
    for (sa, sb), c in in_main.items():
        if sa in sects:
            print("  comp->main only: %s -> %s (%d links)" % (sdesc(sa), sdesc(sb), c))

# Touching sector pairs (red walls) between main and other components with no links.
walls = []
for line in open(src):
    p = line.split()
    if p and p[0] == "W" and len(p) >= 9:
        walls.append([int(x) for x in p[1:]])
main_sects = Counter(nodes[i][3] for i in main)
linked = set()
for a, b, typ, flags, cost, *_ in links:
    linked.add((nodes[a][3], nodes[b][3]))
print("\nred walls from main sectors into non-main sectors with no links either way:")
seen = set()
for x1, y1, x2, y2, red, s, ns, cstat in walls:
    if not red or s not in main_sects or ns in main_sects or (s, ns) in seen:
        continue
    seen.add((s, ns))
    if (s, ns) in linked or (ns, s) in linked:
        continue
    print("  %s | %s  wall cstat %d len %d" % (sdesc(s), sdesc(ns), cstat, int(((x2 - x1) ** 2 + (y2 - y1) ** 2) ** 0.5)))

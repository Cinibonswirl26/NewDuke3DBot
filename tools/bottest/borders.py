#!/usr/bin/env python3
"""Why graph regions are cut off: totals over bot_split_report files.

Usage: borders.py DIR [--maps E1L1,E2L2] [--detail]

DIR holds <map>.split files (logsweep.sh with SPLITS=1, any tick count: the
report is made when the map is built). Each region outside the main graph
component lists its closest border node pairs, each tested out of the
region and into it (walk, crouch, jump). Reasons:
  linked      the link exists (that direction is fine)
  link-ok:T   the build's own link test makes a link of type T for this pair:
              the build never tried it (a candidate gap)
  walk-ok     the walking sweep works but the link test refuses it
  drop-ok     a survivable drop works: a link should exist
  lethal-drop the walk works but the fall kills (no link, rightly)
  jump:N>0    a jump works (N ticks): a link should exist
  step:H/gapG blocked by a step H units up (G: room above it)
  wall        a solid wall
  blockwall   a blocking wall in an opening (fence, glass, force field): pic/overpic
  sprite:PIC  a blocking sprite
  headroom    too low to stand or crouch
  layer       the sweep ends on another floor (a drop to a level below)
  void        leaves the map or enters an exit
Prints, per reason, how many pairs and regions (and spawns in those regions)
have it, out and in, and the regions where some pair could work (graph gaps).
Run with python3 -I. Nothing is written.
"""
import collections
import pathlib
import re
import sys

REGION = re.compile(r"REGION comp (\d+) nodes (\d+) spawns (\d+) traps (\d+)")
PAIR = re.compile(r"PAIR comp (\d+) sect (\d+) -> comp (\d+)( \(main\))? sect (\d+) dist (\d+)(?: nodes \d+ \d+)? \| out: (.*?) \| in: (.*)")


def kind(reason):
    first = reason.split()[0]
    if first.startswith("link-ok") or first == "linked":
        return first
    if first.startswith("lethal-drop") or first.startswith("drop-ok"):
        return first.split(":")[0]
    if first.startswith("blockwall"):
        return "blockwall"
    if first.startswith("step:"):
        h = int(first[5:].split("/")[0])
        return "step>%d" % (24 if h <= 24 else 48 if h <= 48 else 96 if h <= 96 else 999)
    if first.startswith("sprite:"):
        return "sprite"
    return first


def jump_ok(reason):
    m = re.search(r"jump:(\d+)", reason)
    return m is not None and int(m.group(1)) > 0


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        sys.exit(1)
    d = pathlib.Path(args[0])
    maps = set(args[args.index("--maps") + 1].upper().split(",")) if "--maps" in args else None
    detail = "--detail" in args
    pairs_out = collections.Counter()
    pairs_in = collections.Counter()
    reg_out = collections.defaultdict(set)
    reg_in = collections.defaultdict(set)
    spawn_of = {}
    workable = []
    sprites = collections.Counter()
    for f in sorted(d.glob("*.split")):
        m = f.stem.upper()
        if maps and m not in maps:
            continue
        cur = None
        for line in f.read_text(errors="replace").splitlines():
            r = REGION.match(line)
            if r:
                cur = (m, int(r.group(1)))
                spawn_of[cur] = int(r.group(3))
                continue
            p = PAIR.match(line)
            if not p or cur is None:
                continue
            out_r, in_r = p.group(7), p.group(8)
            ko, ki = kind(out_r), kind(in_r)
            pairs_out[ko] += 1
            pairs_in[ki] += 1
            reg_out[ko].add(cur)
            reg_in[ki].add(cur)
            for rr in (out_r, in_r):
                if rr.startswith("sprite:") or rr.startswith("blockwall:"):
                    sprites[rr.split()[0]] += 1
            if ko.startswith("link-ok") or ki.startswith("link-ok"):
                workable.append((m, cur[1], spawn_of[cur], p.group(2), p.group(5), p.group(6), out_r, in_r, bool(p.group(4))))
    kinds = sorted(set(pairs_out) | set(pairs_in), key=lambda k: -(pairs_out[k] + pairs_in[k]))
    print("%-12s %8s %8s %10s %10s %12s" % ("reason", "out", "in", "regs out", "regs in", "spawns(out)"))
    for k in kinds:
        print("%-12s %8d %8d %10d %10d %12d" % (k, pairs_out[k], pairs_in[k], len(reg_out[k]), len(reg_in[k]),
                                                sum(spawn_of[r] for r in reg_out[k])))
    regions = set(spawn_of)
    print("\n%d regions (%d spawns); %d border pairs the link test would link (pairs never tried), in %d regions (%d spawns)" % (
        len(regions), sum(spawn_of.values()), len(workable), len({(w[0], w[1]) for w in workable}),
        sum(spawn_of[(m, c)] for m, c in {(w[0], w[1]) for w in workable})))
    if sprites:
        print("blocking sprites/walls by picnum: " + ", ".join("%s x%d" % kv for kv in sprites.most_common(14)))
    if detail:
        for w in sorted(workable, key=lambda w: (-w[2], w[0])):
            print("  %-6s comp %-4s spawns %d  sect %s -> %s%s dist %s | out: %s | in: %s" % (
                w[0], w[1], w[2], w[3], w[4], " (main)" if w[8] else "", w[5], w[6], w[7]))


if __name__ == "__main__":
    main()

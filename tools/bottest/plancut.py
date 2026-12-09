#!/usr/bin/env python3
"""Why do plans fail? Tally PLANCUT lines.

With bot_debug 1, every failed plan logs a PLANFAIL line (start and goal, with
their graph components), then a PLANCUT line: how many nodes the search
reached, and the links that cut that part off from the rest, grouped by
reason, sector pair and door/panel sector (Path_DebugPlanCut in bot_path.cpp).
By default only plans whose start and goal share a component are counted
(something at run time cut them apart); --across counts the others instead
(the bot stands in a region the graph does not join to its goal's: a trap,
or a region whose way out is a lock or a breakable). Reasons:
  locked-far     a locked door whose switches can't be walked to from here
  locked-gaveup  this bot gave up on the door's switch lately
  locked-detour  the bot is on a switch detour (no locked links inside one)
  locked-spent   only spent touchplates opened it
  bridge / bridge-detour / swing   a turned-out bridge or open swing panel
  break-busy     a sealed breakable, while this bot is on another detour
  break-gaveup   a sealed breakable this bot gave up blasting lately
  break-notrigger  a sealed breakable with no trigger this bot can set off now
  pad            a teleporter pad's state
  frame          a link to a moving sector that has moved away
  trap, fuel     into a trap region / a jetpack flight without the fuel
                 (nearly always cut; shown only when nothing else is)

Usage: plancut.py LOGDIR... [--maps E1L2,E4L7] [--top 15] [--across]
Several folders (seeds) are added up. Run with python3 -I. Nothing is written.
"""
import collections
import glob
import os
import re
import sys

ALWAYS = {"trap", "fuel"}
CUT = re.compile(r" ([a-z-]+) (\d+)->(\d+) \(sect (-?\d+)\) x(\d+);")
HEAD = re.compile(r"PLANCUT p(\d+) reached (\d+) nodes")
FAIL = re.compile(r"PLANFAIL p(\d+) start \d+ \(sect -?\d+ frame -?\d+ comp (\d+)\) goal \d+ \(sect -?\d+ frame -?\d+ comp (\d+)\)")


def main():
    args = sys.argv[1:]
    if not args or args[0] in ("-h", "--help"):
        print(__doc__)
        return
    maps, top, dirs, across = None, 15, [], False
    i = 0
    while i < len(args):
        if args[i] == "--maps":
            maps = set(args[i + 1].upper().split(",")); i += 2
        elif args[i] == "--top":
            top = int(args[i + 1]); i += 2
        elif args[i] == "--across":
            across = True; i += 1
        else:
            dirs.append(args[i]); i += 1

    per_map = collections.Counter()
    causes = collections.Counter()
    sizes = collections.defaultdict(list)
    for d in dirs:
        for path in sorted(glob.glob(os.path.join(d, "*.log"))):
            m = os.path.basename(path)[:-4]
            if maps and m not in maps:
                continue
            same = {}  # player -> did their last failed plan stay in one component?
            for line in open(path, errors="replace"):
                f = FAIL.search(line)
                if f:
                    same[f.group(1)] = f.group(2) == f.group(3)
                    continue
                h = HEAD.search(line)
                if not h or same.get(h.group(1), True) == across:
                    continue
                per_map[m] += 1
                cuts = [(w, int(a), int(b), int(s)) for w, a, b, s, _ in CUT.findall(line)]
                real = [c for c in cuts if c[0] not in ALWAYS] or cuts
                # A failure is charged once to each door/panel it names.
                for key in sorted({(m, w, str(s) if s >= 0 else "%d->%d" % (a, b)) for w, a, b, s in real}):
                    causes[key] += 1
                    sizes[key].append(int(h.group(2)))

    print("failed plans %s, by map:" % ("across components" if across else "within one component"))
    print("  " + ", ".join("%s %d" % kv for kv in per_map.most_common()))
    print("\ntop causes (a failure names every door it was cut off by):")
    print("  %-6s %-14s %-12s %6s %s" % ("map", "reason", "sector", "plans", "nodes reached (median)"))
    for (m, w, s), n in causes.most_common(top):
        r = sorted(sizes[(m, w, s)])
        print("  %-6s %-14s %-12s %6d %d" % (m, w, s, n, r[len(r) // 2]))


if __name__ == "__main__":
    main()

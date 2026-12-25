#!/usr/bin/env python3
"""What the dumb stuck seconds are: the STUCKW lines of bot_debug 1 logs.

Usage: python3 -I tools/bottest/stuckwhy.py LOGDIR [LOGDIR...] [--maps E1L2,E3L1] [--top N] [--door]

--door lists the door seconds (at a switch, clear of a swing door) by detour instead.

A stuck second is a one-second window in which a live bot moved under 256 units.
The report splits them by cause (fight, lift, door, blast, wait, nocall, noplan,
noway, path); bot_debug 1 logs a STUCKW line for each of the last three, the ones
a player would not make. This groups those lines by what the bot was doing.
(Since 2026-12-25 most waits on a taken item's spot are their own class, wait,
and are not logged: "respawn" below is what is left of them, and older logs.)

  noplan  (no path to follow)
    no-goal       roaming with no patrol spot (roam -1): the goal is where it stands
    fail-wait     its last plan to this goal failed; waiting before trying again
    respawn       its item goal is taken (hidden): waiting on the spot for it to come back
    detour        on a switch detour, between plans
    replan        none of these: a plan is due (a repath, a new goal)
  noway   (the last plan searched the graph and found no way)
    confined / item / roam / hunt: what the goal was
  path    (following a path and not getting anywhere)
    respawn       on its last waypoint, at an item goal that is taken: waiting there
                  (an item a player cannot stand on, by a wall: it keeps re-arriving)
    at-end        past the last waypoint (arrived near, not at, the goal)
    partial       the path ends short of the goal (budget, or unreached)
    following     an ordinary path: see the sectors

and lists, per group, the maps and sectors where most of the seconds were.
"""
import collections
import os
import re
import sys

LINE = re.compile(
    r"STUCKW p(\d+) (\w+) pos (-?\d+) (-?\d+) (-?\d+) sect (-?\d+) ctx (\d+) goal sect (-?\d+) node (-?\d+) valid (\d+) "
    r"wp (-?\d+)/(-?\d+) partial (\d+) unreached (\d+) noway (\d+) planned (-?\d+) ago, failgoal (-?\d+) for (-?\d+), "
    r"detour (-?\d+), blast (-?\d+), roam (-?\d+), item (-?\d+) hidden (\d+), player (-?\d+), confined (\d+), giveup (-?\d+)"
    r"(?:, on (-?\d+) pic (-?\d+) floor (-?\d+))?")
CTX_ITEM, CTX_ROAM = 32, 64


def kind(d):
    if d["why"] == "door":
        return "detour %d" % d["detour"] if d["detour"] >= 0 else "no detour"
    if d["why"] == "noplan":
        if d["detour"] >= 0:
            return "detour"
        if d["ctx"] & CTX_ROAM and d["roam"] < 0:
            return "no-goal"
        if d["failfor"] > 0 and d["failgoal"] == d["node"]:
            return "fail-wait"
        if d["hidden"]:
            return "respawn"
        return "replan"
    if d["why"] == "noway":
        if d["confined"]:
            return "confined"
        if d["ctx"] & CTX_ITEM:
            return "item"
        if d["ctx"] & CTX_ROAM:
            return "roam"
        return "hunt"
    if d["hidden"] and d["ctx"] & CTX_ITEM and d["len"] > 0 and d["cur"] >= d["len"] - 1:
        return "respawn"
    if d["len"] > 0 and d["cur"] >= d["len"]:
        return "at-end"
    if d["partial"] or d["unreached"]:
        return "partial"
    return "following"


def main():
    args = sys.argv[1:]
    maps, top = None, 6
    if "--maps" in args:
        i = args.index("--maps")
        maps = set(args[i + 1].upper().split(","))
        del args[i:i + 2]
    door = "--door" in args  # the door seconds (at a switch, clear of a swing door) instead
    if door:
        args.remove("--door")
    if "--top" in args:
        i = args.index("--top")
        top = int(args[i + 1])
        del args[i:i + 2]
    if not args:
        print(__doc__)
        sys.exit(1)

    groups = collections.Counter()
    where = collections.defaultdict(collections.Counter)
    bymap = collections.defaultdict(collections.Counter)
    total = 0
    for d in args:
        for name in sorted(os.listdir(d)):
            if not name.endswith(".log"):
                continue
            m = name[:-4].upper()
            if maps and m not in maps:
                continue
            for line in open(os.path.join(d, name), errors="replace"):
                r = LINE.search(line)
                if not r:
                    continue
                v = r.groups()
                if (v[1] == "door") != door:
                    continue
                rec = dict(why=v[1], sect=int(v[5]), ctx=int(v[6]), gsect=int(v[7]), node=int(v[8]), valid=int(v[9]),
                           cur=int(v[10]), len=int(v[11]), partial=int(v[12]), unreached=int(v[13]), noway=int(v[14]),
                           failgoal=int(v[16]), failfor=int(v[17]), detour=int(v[18]), roam=int(v[20]), hidden=int(v[22]), confined=int(v[24]))
                g = (rec["why"], kind(rec))
                groups[g] += 1
                where[g]["%s sect %d" % (m, rec["sect"])] += 1
                bymap[g][m] += 1
                total += 1

    print("%d %s stuck seconds in %d folder(s)" % (total, "door" if door else "dumb", len(args)))
    for g, n in sorted(groups.items(), key=lambda kv: -kv[1]):
        print("  %-7s %-10s %6d  %5.1f%%   maps: %s" % (g[0], g[1], n, 100.0 * n / max(total, 1),
                                                   ", ".join("%s %d" % kv for kv in bymap[g].most_common(4))))
        print("                            where: %s" % ", ".join("%s (%d)" % kv for kv in where[g].most_common(top)))


if __name__ == "__main__":
    main()

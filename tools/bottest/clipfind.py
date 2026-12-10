#!/usr/bin/env python3
"""Find moments worth filming in bot_debug 1 logs (they need the TICK stamps).

Usage: clipfind.py LOGDIR [--maps E1L1,E2L4] [--top 40] [--min 4]

Prints one line per moment, worst first: map, player, the ticks to film, what
it is. Kinds:
  stuck   a run of dumb stuck seconds (STUCKW noplan / noway / path) of one bot
  loop    a STUCK-LOOP (the bot gave up on a waypoint it kept failing)
  fall    a death by falling
  self    a death by the bot's own weapon
Film one with clips.sh (bot_clip), which replays the same map and seed.
"""
import argparse
import os
import re
import sys

DUMB = {"noplan", "noway", "path"}
SEC = 30  # game ticks a second


def scan(path):
    out = []
    tick = 0
    runs = {}  # player -> [start, last, kinds, sect, pos]
    re_w = re.compile(r"STUCKW p(\d+) (\w+) pos (-?\d+) (-?\d+) (-?\d+) sect (\d+)")
    re_l = re.compile(r"STUCK-LOOP p(\d+) pos \S+ \S+ \S+ sect (\d+) -> node \d+ sect (\d+)")
    re_d = re.compile(r"DEATH p(\d+) pos \S+ \S+ \S+ sect (\d+) .*falling (-?\d+).* by p(-?\d+) pic (-?\d+) weapon (-?\d+)")

    def close(p):
        start, last, kinds, sect, _ = runs.pop(p)
        secs = (last - start) // SEC + 1
        kind = max(sorted(set(kinds)), key=kinds.count)
        out.append(dict(kind="stuck", p=p, at=start, secs=secs, sect=sect, why=kind))

    with open(path, errors="replace") as f:
        for line in f:
            i = line.find("TICK ")
            if i >= 0 and line[i + 5:].strip().isdigit():
                tick = int(line[i + 5:])
                for p in [p for p, r in runs.items() if tick - r[1] > 2 * SEC]:
                    close(p)
                continue
            m = re_w.search(line)
            if m:
                p, why = int(m[1]), m[2]
                pos = (int(m[3]), int(m[4]))
                if why not in DUMB:
                    if p in runs:
                        close(p)
                    continue
                r = runs.get(p)
                # The same stop: within two seconds and 1024 units of the last one.
                if r and abs(pos[0] - r[4][0]) + abs(pos[1] - r[4][1]) < 1024:
                    r[1] = tick
                    r[2].append(why)
                else:
                    if r:
                        close(p)
                    runs[p] = [tick, tick, [why], int(m[6]), pos]
                continue
            m = re_l.search(line)
            if m:
                out.append(dict(kind="loop", p=int(m[1]), at=tick, secs=0, sect=int(m[2]), why="to sect " + m[3]))
                continue
            m = re_d.search(line)
            if m:
                p, by = int(m[1]), int(m[4])
                if int(m[3]) != 0:
                    out.append(dict(kind="fall", p=p, at=tick, secs=0, sect=int(m[2]), why="fell"))
                elif by == p:
                    out.append(dict(kind="self", p=p, at=tick, secs=0, sect=int(m[2]), why="weapon " + m[6]))
    for p in list(runs):
        close(p)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("logdir")
    ap.add_argument("--maps")
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--min", type=int, default=4, help="shortest stuck run, in seconds")
    ap.add_argument("--kind")
    a = ap.parse_args()
    maps = set(a.maps.split(",")) if a.maps else None
    rows = []
    for fn in sorted(os.listdir(a.logdir)):
        if not fn.endswith(".log"):
            continue
        name = fn[:-4]
        if maps and name not in maps:
            continue
        for e in scan(os.path.join(a.logdir, fn)):
            if e["kind"] == "stuck" and e["secs"] < a.min:
                continue
            if a.kind and e["kind"] != a.kind:
                continue
            e["map"] = name
            rows.append(e)
    rows.sort(key=lambda e: (-e["secs"], e["map"], e["at"], e["p"]))
    for e in rows[: a.top]:
        if e["kind"] == "stuck":
            lo, hi = e["at"] - 4 * SEC, e["at"] + min(e["secs"], 8) * SEC
        else:
            lo, hi = e["at"] - 7 * SEC, e["at"] + 2 * SEC
        print("%-6s p%d %5d-%5d  %-5s %3ds sect %-4d %s" % (e["map"], e["p"], max(lo, 1), hi, e["kind"], e["secs"], e["sect"], e["why"]))
    kinds = {}
    for e in rows:
        kinds[e["kind"]] = kinds.get(e["kind"], 0) + 1
    print("total:", ", ".join("%s %d" % kv for kv in sorted(kinds.items())), file=sys.stderr)


if __name__ == "__main__":
    main()

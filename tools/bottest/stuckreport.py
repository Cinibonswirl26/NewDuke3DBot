#!/usr/bin/env python3
"""Classify STUCK events from logsweep.sh logs (bot_debug 1).

Usage: python3 -I tools/bottest/stuckreport.py tools/bottest/logs [--examples N] [--cat NAME]

Each STUCK line is followed by a STUCKX line with extra context. The
categories are heuristics, checked in order; the first that matches wins.
"""
import collections
import pathlib
import re
import sys

STUCK = re.compile(
    r"STUCK p(\d+) pos (-?\d+) (-?\d+) (-?\d+) sect (-?\d+) -> wp (\d+)/(\d+) node (\d+) "
    r"\((-?\d+) (-?\d+) (-?\d+) sect (-?\d+)\) type (\d+) flags (\d+) lsect (-?\d+) dist (\d+)")
STUCKX = re.compile(r"STUCKX p(\d+) (.*)")

LINK_TYPES = ["WALK", "CROUCH", "DROP", "JUMP", "SWIM", "DIVE", "SURFACE", "TELEPORT", "RIDE", "JETPACK"]
CTX_COMBAT, CTX_STRAFE, CTX_DODGE, CTX_SEE, CTX_LEDGE = 1, 2, 4, 8, 16


def parse_x(rest):
    toks = rest.split()
    out = {}
    i = 0
    while i < len(toks):
        k = toks[i]
        if k in ("pin", "vel"):
            out[k] = (int(toks[i + 1]), int(toks[i + 2]))
            i += 3
        elif k == "near":
            m = re.match(r"(-?\d+)\(p(-?\d+)\)", toks[i + 1])
            out["near"] = int(m.group(1))
            i += 2
        else:
            out[k] = int(toks[i + 1])
            i += 2
    return out


def classify(e):
    x = e["x"]
    ltype = e["type"]
    if x["gap"] > 10 and x["gapago"] < 50:
        return "resumed-after-gap"
    if x["moved"] > 20000:
        return "teleported/respawned"
    if x["near"] < 200:
        return "player-blocking"
    if ltype != 0:
        return "link-" + (LINK_TYPES[ltype] if ltype < len(LINK_TYPES) else str(ltype))
    if e["flags"] & 1:  # NLF_DOOR
        return "door"
    if e["dist"] < 80 and abs(x["dz"]) >= 28:
        return "at-node-wrong-height"
    if x["ctx"] & (CTX_COMBAT | CTX_DODGE):
        return "combat-push"
    if x["ctx"] & CTX_LEDGE:
        return "ledge-guard"
    if x["lastwp"] and x["moved"] < 400:
        return "final-approach-blocked"
    if x["moved"] < 400:
        pin = x["pin"]
        if abs(pin[0]) + abs(pin[1]) > 1500:
            return "pushing-wall"
        return "not-moving"
    if x["ctx"] & CTX_STRAFE:
        return "strafe-drift"
    return "moving-no-progress"


def main():
    args = sys.argv[1:]
    examples = 0
    only = None
    if "--examples" in args:
        i = args.index("--examples")
        examples = int(args[i + 1])
        del args[i:i + 2]
    if "--cat" in args:
        i = args.index("--cat")
        only = args[i + 1]
        del args[i:i + 2]
    d = pathlib.Path(args[0] if args else "tools/bottest/logs")

    cats = collections.Counter()
    per_map = collections.defaultdict(collections.Counter)
    ex = collections.defaultdict(list)
    total = 0
    for log in sorted(d.glob("*.log")):
        pending = {}
        for line in log.read_text(errors="replace").splitlines():
            m = STUCK.search(line)
            if m:
                g = list(map(int, m.groups()))
                pending[g[0]] = dict(p=g[0], pos=g[1:4], sect=g[4], wp=g[5], len=g[6], node=g[7], npos=g[8:11],
                                     nsect=g[11], type=g[12], flags=g[13], lsect=g[14], dist=g[15], line=line.strip())
                continue
            m = STUCKX.search(line)
            if m and int(m.group(1)) in pending:
                e = pending.pop(int(m.group(1)))
                e["x"] = parse_x(m.group(2))
                e["xline"] = line.strip()
                c = classify(e)
                total += 1
                cats[c] += 1
                per_map[log.stem][c] += 1
                if len(ex[c]) < 400:
                    ex[c].append((log.stem, e))

    print(f"{total} stuck events in {len(per_map)} maps")
    for c, n in cats.most_common():
        worst = sorted(per_map.items(), key=lambda kv: -kv[1][c])[:4]
        print(f"  {c:26s} {n:6d} {100.0 * n / max(total, 1):5.1f}%   worst: " +
              ", ".join(f"{m} {cnt[c]}" for m, cnt in worst if cnt[c]))
    if examples:
        for c, lst in ex.items():
            if only and c != only:
                continue
            print(f"\n== {c}")
            step = max(1, len(lst) // examples)
            for m, e in lst[::step][:examples]:
                print(f"{m}: {e['line'].split('| ', 1)[-1]}\n      {e['xline'].split('| ', 1)[-1]}")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Combat A/B report: the current combat code against the original (baseline).

Usage: python3 -I tools/bottest/abreport.py FOLDER [FOLDER...] [--stuck] [--deaths]

Each FOLDER is a logsweep.sh output made with AB=1 (bot_ab 1: odd-numbered bots
fight with the baseline code; player 0 is the idle local player, so run 9
players for 4 against 4). Prints, per folder and group: kills, deaths,
suicides, damage dealt / taken / to self, time with an enemy in sight, how
often a bot fires when it sees one, damage per round fired by weapon, the
new code's share of kills and damage, and navigation rates per minute alive
(stuck events, goals reached and failed, items) - a group that navigates
more gets stuck more, so compare stuck events per goal reached.

--stuck   stuck causes (stuckreport.py's categories) per group, with how many
          happened with an enemy in sight or while strafing.
--deaths  deaths that weren't another player's doing: own rockets, pipebombs,
          falls, hazards, by group (from the DEATH lines).
"""
import collections
import json
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import stuckreport  # noqa: E402

TICKS_PER_MIN = 30 * 60
WEAPONS = ((1, "pistol"), (2, "shotgun"), (3, "chaingun"), (4, "rpg"), (5, "pipe"), (7, "devast"), (9, "freeze"))
GROUPS = ("new", "base")
DEATH = re.compile(r"DEATH p(\d+) .* by p(-?\d+) pic (-?\d+) weapon (-?\d+)")
# What hit them last (actor htpicnum, Atomic names.h). "by p-1": no player
# owned it any more (e.g. the shooter had died since).
PICS = {2605: "RPG rocket", 26: "pipebomb", 2566: "tripbomb", 1670: "RADIUSEXPLOSION (pipebomb, barrel)", 2595: "SHOTSPARK1 (bullet)",
        2521: "KNEE (kick)", 1646: "SHRINKSPARK", 1641: "FREEZEBLAST", 1405: "APLAYER (stomp, squish)", 7: "CYCLER"}


def group_of(player):
    return "new" if player % 2 == 0 else "base"


def bots(folder):
    for f in sorted(pathlib.Path(folder).glob("*.json")):
        rep = json.loads(f.read_text())
        for b in rep.get("bots", []):
            if b.get("ab", -1) >= 0:
                yield b


def totals(folder):
    tot = {g: collections.Counter() for g in GROUPS}
    weap = {g: [[0, 0] for _ in range(12)] for g in GROUPS}
    for b in bots(folder):
        g = GROUPS[b["ab"]]
        for k in ("kills", "deaths", "suicides", "seeTicks", "fireTicks", "aliveTicks", "dmgDealt", "dmgTaken", "dmgSelf",
                  "stuckEvents", "goalsReached", "goalsFailed", "itemsPicked"):
            tot[g][k] += b.get(k, 0)
        for w in range(12):
            weap[g][w][0] += b.get("dmgW", [0] * 12)[w]
            weap[g][w][1] += b.get("ammoW", [0] * 12)[w]
    return tot, weap


def report(folder):
    tot, weap = totals(folder)
    print(pathlib.Path(folder).name)
    if not tot["new"]["aliveTicks"]:
        print("  no A/B data (was the sweep run with AB=1?)")
        return
    for g in GROUPS:
        x = tot[g]
        mins = max(x["aliveTicks"] / TICKS_PER_MIN, 1e-9)
        print(f"  {g:4s} kills {x['kills']:5d} deaths {x['deaths']:5d} suicides {x['suicides']:4d} | dmg {x['dmgDealt']:7d} "
              f"taken {x['dmgTaken']:7d} self {x['dmgSelf']:6d} | in sight {100 * x['seeTicks'] / max(x['aliveTicks'], 1):.1f}% "
              f"firing {100 * x['fireTicks'] / max(x['seeTicks'], 1):.1f}% of it")
        print("       dmg per round: " + " ".join(
            f"{n} {weap[g][w][0] / weap[g][w][1]:.1f} ({weap[g][w][1]})" for w, n in WEAPONS if weap[g][w][1]))
        print(f"       per min alive: stuck {x['stuckEvents'] / mins:.2f}, goals reached {x['goalsReached'] / mins:.2f}, "
              f"failed {x['goalsFailed'] / mins:.2f}, items {x['itemsPicked'] / mins:.2f}; "
              f"stuck per goal reached {x['stuckEvents'] / max(x['goalsReached'], 1):.2f}")
    k0, k1 = tot["new"]["kills"], tot["base"]["kills"]
    d0, d1 = tot["new"]["dmgDealt"], tot["base"]["dmgDealt"]
    print(f"  new code's share: kills {100 * k0 / max(k0 + k1, 1):.1f}%, damage {100 * d0 / max(d0 + d1, 1):.1f}%")


def stuck(folder):
    c = collections.Counter()
    for log in sorted(pathlib.Path(folder).glob("*.log")):
        pending = {}
        for line in log.read_text(errors="replace").splitlines():
            m = stuckreport.STUCK.search(line)
            if m:
                g = list(map(int, m.groups()))
                pending[g[0]] = dict(p=g[0], pos=g[1:4], sect=g[4], wp=g[5], len=g[6], node=g[7], npos=g[8:11], nsect=g[11],
                                     type=g[12], flags=g[13], lsect=g[14], dist=g[15])
                continue
            m = stuckreport.STUCKX.search(line)
            if m and int(m.group(1)) in pending:
                e = pending.pop(int(m.group(1)))
                e["x"] = stuckreport.parse_x(m.group(2))
                cat, g, ctx = stuckreport.classify(e), group_of(e["p"]), e["x"]["ctx"]
                c[(cat, g, "all")] += 1
                if ctx & stuckreport.CTX_SEE:
                    c[(cat, g, "see")] += 1
                if ctx & stuckreport.CTX_STRAFE:
                    c[(cat, g, "strafe")] += 1
    cats = sorted({k[0] for k in c}, key=lambda k: -(c[(k, "new", "all")] + c[(k, "base", "all")]))
    print(f"  {'stuck cause':26s} {'new':>6s} {'(sight':>7s} {'strafe)':>8s} {'base':>6s} {'(sight':>7s} {'strafe)':>8s}")
    for k in cats:
        print(f"  {k:26s} " + " ".join(f"{c[(k, g, 'all')]:6d} {c[(k, g, 'see')]:7d} {c[(k, g, 'strafe')]:8d}" for g in GROUPS))


def deaths(folder):
    c = collections.Counter()
    for log in sorted(pathlib.Path(folder).glob("*.log")):
        for line in log.read_text(errors="replace").splitlines():
            m = DEATH.search(line)
            if not m:
                continue
            p, killer, pic, w = map(int, m.groups())
            if killer >= 0 and killer != p:
                continue
            how = ("own " if killer == p else "") + PICS.get(pic, f"pic {pic}")
            c[(how, group_of(p))] += 1
    print(f"  {'death not by an enemy':38s} {'new':>6s} {'base':>6s}")
    for how in sorted({k[0] for k in c}, key=lambda h: -(c[(h, 'new')] + c[(h, 'base')])):
        print(f"  {how:38s} {c[(how, 'new')]:6d} {c[(how, 'base')]:6d}")


def main():
    args = sys.argv[1:]
    flags = {a for a in args if a.startswith("--")}
    folders = [a for a in args if not a.startswith("--")]
    if not folders:
        print(__doc__)
        sys.exit(1)
    for f in folders:
        report(f)
        if "--stuck" in flags:
            stuck(f)
        if "--deaths" in flags:
            deaths(f)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Summarise bot_navtest JSON reports written by tools/bottest/sweep.sh.

Usage: summarize.py <dir-with-json> [--json summary.json]
       summarize.py <dir1> <dir2> ...   (e.g. logs-s1 logs-s2 logs-s3 from
                                         SEEDS="1 2 3" logsweep.sh: headline
                                         numbers per folder, mean and spread)
"""
import json
import os
import sys

TICKS_PER_SEC = 30


def load(directory):
    reports = []
    for name in sorted(os.listdir(directory)):
        if not name.endswith(".json") or name == "summary.json":
            continue
        with open(os.path.join(directory, name)) as f:
            try:
                rep = json.load(f)
            except json.JSONDecodeError as e:
                rep = {"error": "bad json: %s" % e}
        rep["_name"] = name[:-5]
        reports.append(rep)
    # E1L1 < E1L2 < ... < E1L10
    def key(r):
        n = r["_name"]
        try:
            return (int(n[1]), int(n[3:]))
        except ValueError:
            return (99, 0)
    return sorted(reports, key=key)


def map_row(rep):
    if "error" in rep:
        return {"map": rep["_name"], "error": rep["error"]}
    bots = rep.get("bots", [])
    alive = sum(b["aliveTicks"] for b in bots) or 1
    alive_min = alive / (TICKS_PER_SEC * 60.0)
    row = {
        "map": rep["_name"],
        "sectors": rep.get("numsectors", 0),
        "speed": sum(b["distance"] for b in bots) / (alive / TICKS_PER_SEC),
        "stuck_per_min": sum(b["stuckSeconds"] for b in bots) / alive_min,
        # Stuck seconds by what the bot was doing (reports since 2026-12-09).
        **{"stuck_%s_per_min" % k: sum(b["stuckBy"][k] for b in bots) / alive_min
           for k in STUCK_BY if bots and all(k in b.get("stuckBy", {}) for b in bots)},
        "stuck_ev_per_min": sum(b.get("stuckEvents", 0) for b in bots) / alive_min,
        "repaths_per_min": sum(b.get("repaths", 0) for b in bots) / alive_min,
        "stranded_per_min": sum(b.get("strandedTicks", 0) for b in bots) / TICKS_PER_SEC / alive_min,
        "avoids_per_min": sum(b.get("avoids", 0) for b in bots) / alive_min,
        "stranded_top": rep.get("stranded", []),
        "deaths": sum(b["deaths"] for b in bots),
        "fall_deaths": sum(b["fallDeaths"] for b in bots),
        "frags": sum(b["frags"] for b in bots),
        "us_think": max((b["usPerThink"] for b in bots), default=0),
        "items": sum(b.get("itemsPicked", 0) for b in bots),
        "goals_ok": sum(b.get("goalsReached", 0) for b in bots),
        "goals_fail": sum(b.get("goalsFailed", 0) for b in bots),
        "kills": sum(b.get("kills", 0) for b in bots),
        "suicides": sum(b.get("suicides", 0) for b in bots),
        "dmg_dealt": sum(b.get("dmgDealt", 0) for b in bots),
        "dmg_self": sum(b.get("dmgSelf", 0) for b in bots),
        "see_ticks": sum(b.get("seeTicks", 0) for b in bots),
        "fire_ticks": sum(b.get("fireTicks", 0) for b in bots),
        "alive_ticks": alive,
        "dmg_w": [sum(b.get("dmgW", [0] * 12)[w] for b in bots) for w in range(12)],
        "ammo_w": [sum(b.get("ammoW", [0] * 12)[w] for b in bots) for w in range(12)],
        # Weapons in hand and time to a real gun (reports since 2026-12-09).
        "held_w": [sum(b.get("heldW", [0] * 12)[w] for b in bots) for w in range(12)],
        "see_w": [sum(b.get("seeW", [0] * 12)[w] for b in bots) for w in range(12)],
        "lives": sum(b.get("lives", 0) for b in bots),
        "gun_lives": sum(b.get("gunLives", 0) for b in bots),
        "gun_delay": sum(b.get("gunDelay", 0) for b in bots),
        "gun_ticks": sum(b.get("gunTicks", 0) for b in bots),
        "gun_held": sum(b.get("gunHeld", 0) for b in bots),
    }
    # A/B strength test (bot_ab 1): group 0 = current combat code, group 1 = baseline.
    for g in (0, 1):
        grp = [b for b in bots if b.get("ab", -1) == g]
        row["ab%d_kills" % g] = sum(b.get("kills", 0) for b in grp)
        row["ab%d_deaths" % g] = sum(b.get("deaths", 0) for b in grp)
        row["ab%d_dmg" % g] = sum(b.get("dmgDealt", 0) for b in grp)
        row["ab%d_bots" % g] = len(grp)
    sim = rep.get("simtest", {})
    row["sim_ok"] = (100.0 * sim["within16"] / sim["samples"]) if sim.get("samples") else None
    sec = rep.get("secrets")
    if sec is not None:
        row["secrets"] = len(sec)
        row["sec_found"] = sum(1 for s in sec if s.get("found", -1) >= 0)
        row["sec_reach"] = sum(1 for s in sec if s.get("explorable", 0) > 0)
        row["sec_jet"] = sum(1 for s in sec if s.get("jetpack", 0) > 0)
        row["sec_items"] = sum(s.get("items", 0) for s in sec)
        row["sec_taken"] = sum(s.get("taken", 0) for s in sec)
    rooms = rep.get("exploreRooms")
    if rooms:
        row["rooms"] = rooms.get("coverage")
        row["rooms_bot"] = rooms.get("perBot")
    ex = rep.get("explore")
    if ex:
        row["cov"] = ex.get("coverage")
        row["cov_bot"] = ex.get("perBot")
        row["cov60"] = ex.get("at60")
        row["t75"] = ex.get("t75")
        row["unseen"] = ex.get("unseen", [])
    row["trips"] = sum(b.get("trips", 0) for b in bots)
    row["trips_abandoned"] = sum(b.get("tripsAbandoned", 0) for b in bots)
    row["trips_slow"] = sum(b.get("tripsSlow", 0) for b in bots)
    row["trip_planned"] = sum(b.get("tripPlanned", 0) for b in bots)
    row["trip_actual"] = sum(b.get("tripActual", 0) for b in bots)
    nav = rep.get("nav")
    if nav:
        row["nodes"] = nav.get("nodes", 0)
        row["links"] = nav.get("links", 0)
        row["build_ms"] = nav.get("buildMs", 0)
        row["item_reach"] = nav.get("itemReachPct")
    return row


def totals(rows):
    """Headline numbers for one sweep (one folder)."""
    ok = [r for r in rows if "error" not in r]
    t = {"errors": len(rows) - len(ok)}
    if not ok:
        return t
    avg = lambda k: sum(r[k] for r in ok) / len(ok)
    t.update({
        "speed": avg("speed"), "stuck_s": avg("stuck_per_min"), "stuck_ev": avg("stuck_ev_per_min"),
        **{"stuck_" + k: sum(r["stuck_%s_per_min" % k] for r in ok) / len(ok) for k in STUCK_BY if all("stuck_%s_per_min" % k in r for r in ok)},
        "repaths": avg("repaths_per_min"), "stranded": avg("stranded_per_min"), "avoids": avg("avoids_per_min"), "item_reach": sum(r.get("item_reach") or 0 for r in ok) / len(ok),
        "items": sum(r["items"] for r in ok), "think_us": max(r["us_think"] for r in ok),
        "falls": sum(r["fall_deaths"] for r in ok), "deaths": sum(r["deaths"] for r in ok),
        "goals_fail": sum(r["goals_fail"] for r in ok),
        "kills": sum(r["kills"] for r in ok), "suicides": sum(r["suicides"] for r in ok),
    })
    alive_min = sum(r["alive_ticks"] for r in ok) / (TICKS_PER_SEC * 60.0)
    if alive_min > 0:
        t["dmg_min"] = sum(r["dmg_dealt"] for r in ok) / alive_min
        t["self_dmg_min"] = sum(r["dmg_self"] for r in ok) / alive_min
        t["kills_min"] = t["kills"] / alive_min
    see = sum(r["see_ticks"] for r in ok)
    if see:
        t["fire_pct"] = 100.0 * sum(r["fire_ticks"] for r in ok) / see
        t["see_pct"] = 100.0 * see / sum(r["alive_ticks"] for r in ok)
    # Damage per unit of ammo, by weapon class (accuracy).
    dw = [sum(r["dmg_w"][w] for r in ok) for w in range(12)]
    aw = [sum(r["ammo_w"][w] for r in ok) for w in range(12)]
    for w, name in ((1, "pistol"), (2, "shotgun"), (3, "chaingun"), (4, "rpg"), (5, "pipe"), (7, "devast"), (9, "freeze")):
        if aw[w]:
            t["dpa_" + name] = dw[w] / aw[w]
        t["dmg_" + name] = dw[w]
    t["dmg_pistol_pct"] = 100.0 * dw[1] / max(sum(dw), 1)
    lives = sum(r.get("lives", 0) for r in ok)
    if lives:
        alive = sum(r["alive_ticks"] for r in ok)
        gl = sum(r["gun_lives"] for r in ok)
        t["life_s"] = alive / lives / TICKS_PER_SEC
        t["gun_lives_pct"] = 100.0 * gl / lives
        t["gun_delay_s"] = sum(r["gun_delay"] for r in ok) / max(gl, 1) / TICKS_PER_SEC
        t["gun_have_pct"] = 100.0 * sum(r["gun_ticks"] for r in ok) / alive
        t["gun_held_pct"] = 100.0 * sum(r.get("gun_held", 0) for r in ok) / max(sum(r["gun_ticks"] for r in ok), 1)
        sw = [sum(r["see_w"][w] for r in ok) for w in range(12)]
        t["see_pistol_pct"] = 100.0 * (sw[0] + sw[1]) / max(sum(sw), 1)
    if any(r.get("ab0_bots") for r in ok):
        k0, k1 = sum(r["ab0_kills"] for r in ok), sum(r["ab1_kills"] for r in ok)
        d0, d1 = sum(r["ab0_dmg"] for r in ok), sum(r["ab1_dmg"] for r in ok)
        t["ab_kills"] = "%d:%d" % (k0, k1)
        t["ab_kill_share"] = 100.0 * k0 / max(k0 + k1, 1)
        t["ab_dmg_share"] = 100.0 * d0 / max(d0 + d1, 1)
    sc = [r for r in ok if r.get("secrets") is not None]
    if sc:
        for k in ("sec_found", "secrets", "sec_reach", "sec_jet", "sec_taken"):
            t[k] = sum(r[k] for r in sc)
    rm = [r for r in ok if r.get("rooms") is not None]
    if rm:
        t["rooms"] = sum(r["rooms"] for r in rm) / len(rm)
    ex = [r for r in ok if r.get("cov") is not None]
    if ex:
        t["coverage"] = sum(r["cov"] for r in ex) / len(ex)
        trips = sum(r["trips"] for r in ok)
        t["trips"] = trips
        t["trips_slow_pct"] = 100.0 * sum(r["trips_slow"] for r in ok) / max(trips, 1)
    # The dumb stuck seconds: no plan, no way, or following a path and getting nowhere.
    # (Reports before 2026-12-25 count waits on a taken item's spot in these.)
    if all("stuck_" + k in t for k in ("noplan", "noway", "path")):
        t["stuck_dumb"] = t["stuck_noplan"] + t["stuck_noway"] + t["stuck_path"]
    return t


# Order and format of the headline numbers in multi-folder output.
STUCK_BY = ["fight", "lift", "door", "blast", "wait", "turn", "nocall", "noplan", "noway", "path"]  # bot_debug.cpp STUCKBY_*.

HEADLINE = [("stuck_ev", "stuck events /bot-min", ".2f"), ("stuck_s", "stuck s /bot-min", ".2f")] + \
           [("stuck_" + k, "  of which " + k, ".2f") for k in STUCK_BY] + [("stuck_dumb", "  dumb: the last three", ".2f")] + [
            ("repaths", "repaths /bot-min", ".2f"), ("stranded", "stranded s /bot-min", ".2f"), ("avoids", "feeler avoids /bot-min", ".2f"), ("rooms", "rooms visited %", ".1f"),
            ("coverage", "coverage %", ".1f"), ("item_reach", "item reach %", ".1f"), ("items", "items picked", ".0f"),
            ("sec_found", "secrets found", ".0f"), ("sec_reach", "secrets reachable", ".0f"),
            ("sec_jet", "secrets w/ jetpack", ".0f"), ("sec_taken", "secret pickups", ".0f"),
            ("falls", "fall deaths", ".0f"), ("deaths", "deaths", ".0f"), ("goals_fail", "goals failed", ".0f"),
            ("kills", "kills", ".0f"), ("suicides", "suicides", ".0f"), ("kills_min", "kills /bot-min", ".3f"),
            ("dmg_min", "dmg dealt /bot-min", ".1f"), ("self_dmg_min", "self dmg /bot-min", ".2f"),
            ("see_pct", "enemy in sight %", ".1f"), ("fire_pct", "firing when in sight %", ".1f"),
            ("dpa_pistol", "dmg/ammo pistol", ".2f"), ("dpa_shotgun", "dmg/ammo shotgun", ".2f"), ("dpa_chaingun", "dmg/ammo chaingun", ".2f"),
            ("dpa_rpg", "dmg/ammo rpg", ".1f"), ("dpa_pipe", "dmg/ammo pipebomb", ".1f"), ("dpa_devast", "dmg/ammo devastator", ".2f"),
            ("dpa_freeze", "dmg/ammo freezer", ".2f"), ("dmg_pistol_pct", "pistol share of dmg %", ".1f"),
            ("life_s", "life s", ".1f"), ("gun_lives_pct", "lives with a real gun %", ".1f"), ("gun_delay_s", "s to the first real gun", ".1f"),
            ("gun_have_pct", "alive with a real gun %", ".1f"), ("gun_held_pct", "  of which one in hand %", ".1f"), ("see_pistol_pct", "in sight with boot/pistol %", ".1f"),
            ("ab_kill_share", "A/B: new code's kill share %", ".1f"), ("ab_dmg_share", "A/B: new code's dmg share %", ".1f"),
            ("trips", "trips done", ".0f"), ("speed", "speed u/s", ".0f"), ("think_us", "max think us", ".0f"),
            ("errors", "errors", ".0f")]


def multi(dirs):
    tots = [totals([map_row(r) for r in load(d)]) for d in dirs]
    names = [os.path.basename(os.path.normpath(d)) for d in dirs]
    print("%-22s " % "metric" + " ".join("%10s" % n[-10:] for n in names) + " %10s %8s" % ("mean", "spread"))
    for key, label, spec in HEADLINE:
        vals = [t.get(key) for t in tots]
        if all(v is None for v in vals):
            continue
        have = [v for v in vals if v is not None]
        mean = sum(have) / len(have)
        print("%-22s " % label + " ".join("%10s" % fmt(v, spec) for v in vals) + " %10s %8s" % (format(mean, spec), format(max(have) - min(have), spec)))


def fmt(v, spec):
    if v is None:
        return "-"
    return format(v, spec)


def main():
    args = sys.argv[1:]
    if "--json" in args:
        i = args.index("--json")
        args = args[:i] + args[i + 2:]
    if len(args) > 1:
        multi(args)
        return
    directory = args[0]
    rows = [map_row(r) for r in load(directory)]

    hdr = "%-6s %5s %6s %6s %5s %6s %6s %6s %6s %6s %6s %5s %6s %6s %6s %5s %5s %5s %5s" % (
        "map", "sect", "nodes", "links", "bld", "reach%", "sim%", "speed", "stuck", "stkEv", "deaths", "fall", "goals", "items", "us",
        "cov%", "bot%", "t75", "eff%")
    print(hdr)
    print("-" * len(hdr))
    for r in rows:
        if "error" in r:
            print("%-6s ERROR %s" % (r["map"], r["error"]))
            continue
        goals = r["goals_ok"] + r["goals_fail"]
        print("%-6s %5d %6s %6s %5s %6s %6s %6.0f %6.2f %6.2f %6d %5d %6s %6d %6d" % (
            r["map"], r["sectors"], fmt(r.get("nodes"), "d"), fmt(r.get("links"), "d"),
            fmt(r.get("build_ms"), "d"), fmt(r.get("item_reach"), ".1f"), fmt(r["sim_ok"], ".1f"),
            r["speed"], r["stuck_per_min"], r["stuck_ev_per_min"], r["deaths"], r["fall_deaths"],
            ("%d%%" % (100 * r["goals_ok"] // goals)) if goals else "-", r["items"], r["us_think"])
              + " %5s %5s %5s %5s" % (fmt(r.get("cov"), ".1f"), fmt(r.get("cov_bot"), ".1f"),
                                      "-" if r.get("t75") in (None, -1) else str(r["t75"]),
                                      fmt(100.0 * r["trip_planned"] / r["trip_actual"], ".0f") if r["trip_actual"] else "-"))

    ok = [r for r in rows if "error" not in r]
    if ok:
        print("-" * len(hdr))
        avg = lambda k: sum(r[k] for r in ok) / len(ok)
        print("avg speed %.0f u/s, stuck %.2f s/bot-min, stuck events %.2f/bot-min, item reach %.1f%%, items picked %d, "
              "max think %d us, fall deaths %d, errors %d, repaths %.2f/bot-min" % (
            avg("speed"), avg("stuck_per_min"), avg("stuck_ev_per_min"),
            sum(r.get("item_reach") or 0 for r in ok) / len(ok), sum(r["items"] for r in ok),
            max(r["us_think"] for r in ok), sum(r["fall_deaths"] for r in ok), len(rows) - len(ok), avg("repaths_per_min")))

    if ok and any(r.get("stranded_top") for r in ok):
        spots = sorted(((t, r["map"], s) for r in ok for s, t in r.get("stranded_top", [])), reverse=True)[:8]
        print("stranded %.2f s/bot-min; longest: %s" % (avg("stranded_per_min"),
              ", ".join("%s sect %d %.0fs" % (m, s, t / TICKS_PER_SEC) for t, m, s in spots)))

    ex = [r for r in ok if r.get("cov") is not None]
    if ex:
        t75 = sorted(r["t75"] for r in ex if r.get("t75", -1) >= 0)
        trips = sum(r["trips"] for r in ok)
        started = trips + sum(r["trips_abandoned"] for r in ok)
        planned = sum(r["trip_planned"] for r in ok)
        actual = sum(r["trip_actual"] for r in ok)
        sc = [r for r in ok if r.get("secrets") is not None]
        if sc:
            tot = lambda k: sum(r[k] for r in sc)
            print("secrets: %d found of %d (reachable on foot %d, with jetpack %d); secret pickups taken %d (%d pickups in secret areas)" % (
                tot("sec_found"), tot("secrets"), tot("sec_reach"), tot("sec_jet"), tot("sec_taken"), tot("sec_items")))
        rm = [r for r in ex if r.get("rooms") is not None]
        if rm:
            print("rooms visited (area-weighted): %.1f%% (per bot %.1f%%)" % (sum(r["rooms"] for r in rm) / len(rm), sum(r["rooms_bot"] for r in rm) / len(rm)))
        print("exploration: coverage %.1f%% (per bot %.1f%%), at 60 s %.1f%%, 75%% reached on %d/%d maps (median %s s); "
              "pathfinding: %d trips done of %d started, time vs plan %.0f%%, slow %.1f%%" % (
            sum(r["cov"] for r in ex) / len(ex), sum(r["cov_bot"] for r in ex) / len(ex),
            sum(r.get("cov60") or 0 for r in ex) / len(ex), len(t75), len(ex), t75[len(t75) // 2] if t75 else "-",
            trips, started, 100.0 * planned / actual if actual else 0, 100.0 * sum(r["trips_slow"] for r in ok) / max(trips, 1)))

    if "--json" in sys.argv:
        with open(sys.argv[sys.argv.index("--json") + 1], "w") as f:
            json.dump(rows, f, indent=1)


if __name__ == "__main__":
    main()

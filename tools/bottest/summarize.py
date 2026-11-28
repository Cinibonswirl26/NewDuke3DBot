#!/usr/bin/env python3
"""Summarise bot_navtest JSON reports written by tools/bottest/sweep.sh.

Usage: summarize.py <dir-with-json> [--json summary.json]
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
        "stuck_ev_per_min": sum(b.get("stuckEvents", 0) for b in bots) / alive_min,
        "repaths_per_min": sum(b.get("repaths", 0) for b in bots) / alive_min,
        "deaths": sum(b["deaths"] for b in bots),
        "fall_deaths": sum(b["fallDeaths"] for b in bots),
        "frags": sum(b["frags"] for b in bots),
        "us_think": max((b["usPerThink"] for b in bots), default=0),
        "items": sum(b.get("itemsPicked", 0) for b in bots),
        "goals_ok": sum(b.get("goalsReached", 0) for b in bots),
        "goals_fail": sum(b.get("goalsFailed", 0) for b in bots),
    }
    sim = rep.get("simtest", {})
    row["sim_ok"] = (100.0 * sim["within16"] / sim["samples"]) if sim.get("samples") else None
    nav = rep.get("nav")
    if nav:
        row["nodes"] = nav.get("nodes", 0)
        row["links"] = nav.get("links", 0)
        row["build_ms"] = nav.get("buildMs", 0)
        row["item_reach"] = nav.get("itemReachPct")
    return row


def fmt(v, spec):
    if v is None:
        return "-"
    return format(v, spec)


def main():
    directory = sys.argv[1]
    rows = [map_row(r) for r in load(directory)]

    hdr = "%-6s %5s %6s %6s %5s %6s %6s %6s %6s %6s %6s %5s %6s %6s %6s" % (
        "map", "sect", "nodes", "links", "bld", "reach%", "sim%", "speed", "stuck", "stkEv", "deaths", "fall", "goals", "items", "us")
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
            ("%d%%" % (100 * r["goals_ok"] // goals)) if goals else "-", r["items"], r["us_think"]))

    ok = [r for r in rows if "error" not in r]
    if ok:
        print("-" * len(hdr))
        avg = lambda k: sum(r[k] for r in ok) / len(ok)
        print("avg speed %.0f u/s, stuck %.2f s/bot-min, stuck events %.2f/bot-min, item reach %.1f%%, items picked %d, "
              "max think %d us, fall deaths %d, errors %d, repaths %.2f/bot-min" % (
            avg("speed"), avg("stuck_per_min"), avg("stuck_ev_per_min"),
            sum(r.get("item_reach") or 0 for r in ok) / len(ok), sum(r["items"] for r in ok),
            max(r["us_think"] for r in ok), sum(r["fall_deaths"] for r in ok), len(rows) - len(ok), avg("repaths_per_min")))

    if "--json" in sys.argv:
        with open(sys.argv[sys.argv.index("--json") + 1], "w") as f:
            json.dump(rows, f, indent=1)


if __name__ == "__main__":
    main()

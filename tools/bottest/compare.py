#!/usr/bin/env python3
"""Compare two logsweep.sh results (before / after a change).

Usage: compare.py A B [options]
  A, B      sweep folders (JSON reports + logs). Several seeds of one build can
            be given comma-separated (logs-s1,logs-s2,logs-s3); numbers are then
            averaged over them.
Options:
  --maps N          per-map rows to show for each metric (default 6)
  --count REGEX     count log lines matching REGEX, per group and per map
                    (e.g. 'STUCK p.*lsect 139 ' or 'DEATH .*sect 399')
  --pairs [REGEX]   count STUCK events whose bot sector -> waypoint sector pair
                    is one of the pairs a log line names (default REGEX:
                    'bridged sectors (\\d+)-(\\d+)'); shows whether new links get
                    bots stuck
  --only MAPS       compare only these maps (comma-separated, e.g. E2L6,E4L4),
                    say a one-map run against a full sweep
  --stranded N      top N stranded spots (PLANFAIL with start and goal in
                    different components), by map and sector (default 8)

Run with python3 -I. Nothing is written.
"""
import collections
import importlib.util
import json
import os
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent


def _module(name):
    spec = importlib.util.spec_from_file_location(name, HERE / (name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


summ = _module("summarize")
stuck = _module("stuckreport")

STUCK_RE = re.compile(r"STUCK p\d+ pos -?\d+ -?\d+ -?\d+ sect (-?\d+) -> wp \d+/\d+ node \d+ \(-?\d+ -?\d+ -?\d+ sect (-?\d+)\) type (\d+)")
PLANFAIL_RE = re.compile(r"PLANFAIL p\d+ start \d+ \(sect (-?\d+) frame -?\d+ comp (-?\d+)\) goal \d+ \(sect -?\d+ frame -?\d+ comp (-?\d+)\)")


def per_map(dirs):
    """map -> metric -> mean over the folders."""
    acc = collections.defaultdict(lambda: collections.defaultdict(float))
    for d in dirs:
        for r in summ.load(d):
            row = summ.map_row(r)
            if "error" in row:
                continue
            m = acc[row["map"]]
            for k in ("stuck_ev_per_min", "stuck_per_min", "repaths_per_min", "stranded_per_min", "items", "fall_deaths", "deaths", "goals_fail"):
                m[k] += row[k] / len(dirs)
            for k in ("rooms", "sec_found", "sec_reach", "item_reach"):
                if row.get(k) is not None:
                    m[k] += row[k] / len(dirs)
    return acc


def logs(dirs):
    for d in dirs:
        for f in sorted(pathlib.Path(d).glob("*.log")):
            yield f.stem, f.read_text(errors="replace")


def stuck_categories(dirs):
    """Category -> mean count, by re-running stuckreport's classifier."""
    cats = collections.Counter()
    for _, txt in logs(dirs):
        pending = {}
        for line in txt.splitlines():
            m = stuck.STUCK.search(line)
            if m:
                g = list(map(int, m.groups()))
                pending[g[0]] = dict(p=g[0], type=g[12], flags=g[13], dist=g[15])
                continue
            m = stuck.STUCKX.search(line)
            if m and int(m.group(1)) in pending:
                e = pending.pop(int(m.group(1)))
                e["x"] = stuck.parse_x(m.group(2))
                cats[stuck.classify(e)] += 1
    return {k: v / len(dirs) for k, v in cats.items()}


def planfails(dirs):
    same = 0
    spots = collections.Counter()
    for name, txt in logs(dirs):
        for sect, a, b in PLANFAIL_RE.findall(txt):
            if a == b:
                same += 1
            else:
                spots[(name, int(sect), int(a))] += 1
    n = len(dirs)
    return same / n, {k: v / n for k, v in spots.items()}


def count_regex(dirs, rx):
    per = collections.Counter()
    for name, txt in logs(dirs):
        per[name] += len(rx.findall(txt)) if rx.groups == 0 else sum(1 for _ in rx.finditer(txt))
    return {k: v / len(dirs) for k, v in per.items()}


def pair_stuck(dirs, rx):
    total = onpair = 0
    per = collections.Counter()
    for name, txt in logs(dirs):
        pairs = set()
        for m in rx.finditer(txt):
            a, b = int(m.group(1)), int(m.group(2))
            pairs.add((min(a, b), max(a, b)))
        for s, ns, _ in STUCK_RE.findall(txt):
            total += 1
            s, ns = int(s), int(ns)
            if (min(s, ns), max(s, ns)) in pairs:
                onpair += 1
                per[name] += 1
    n = len(dirs)
    return total / n, onpair / n, {k: v / n for k, v in per.items()}


def only_maps(dirs, names):
    """Folders holding only these maps' files (symlinks in a temporary folder)."""
    import atexit
    import shutil
    import tempfile

    keep = {n.strip().upper() for n in names.split(",") if n.strip()}
    out = []
    for d in dirs:
        t = tempfile.mkdtemp(prefix="compare-only-")
        atexit.register(shutil.rmtree, t, True)
        for f in sorted(pathlib.Path(d).iterdir()):
            if f.name.split(".")[0].upper() in keep:
                os.symlink(f.resolve(), os.path.join(t, f.name))
        out.append(t)
    return out


def main():
    args = sys.argv[1:]
    opts = {}
    pos = []
    i = 0
    while i < len(args):
        a = args[i]
        if a in ("--maps", "--count", "--stranded", "--only"):
            opts[a] = args[i + 1]
            i += 2
        elif a == "--pairs":
            if i + 1 < len(args) and not args[i + 1].startswith("--") and len(pos) >= 2:
                opts[a] = args[i + 1]
                i += 2
            else:
                opts[a] = r"bridged sectors (\d+)-(\d+)"
                i += 1
        else:
            pos.append(a)
            i += 1
    if len(pos) != 2:
        print(__doc__)
        sys.exit(1)
    A, B = (p.split(",") for p in pos)
    if "--only" in opts:
        A, B = only_maps(A, opts["--only"]), only_maps(B, opts["--only"])
    nmaps = int(opts.get("--maps", 6))

    ta = [summ.totals([summ.map_row(r) for r in summ.load(d)]) for d in A]
    tb = [summ.totals([summ.map_row(r) for r in summ.load(d)]) for d in B]
    mean = lambda ts, k: (sum(t[k] for t in ts if k in t) / max(1, sum(1 for t in ts if k in t))) if any(k in t for t in ts) else None
    print("== headline (A: %s, B: %s)" % (",".join(A), ",".join(B)))
    print("%-22s %10s %10s %10s" % ("metric", "A", "B", "B-A"))
    for key, label, spec in summ.HEADLINE:
        va, vb = mean(ta, key), mean(tb, key)
        if va is None and vb is None:
            continue
        d = (vb - va) if (va is not None and vb is not None) else None
        print("%-22s %10s %10s %10s" % (label, summ.fmt(va, spec), summ.fmt(vb, spec), ("%+" + spec) % d if d is not None else "-"))

    ma, mb = per_map(A), per_map(B)
    print("\n== per map (largest changes)")
    for key, label, spec in (("stuck_ev_per_min", "stuck events/bot-min", ".2f"), ("stranded_per_min", "stranded s/bot-min", ".2f"), ("items", "items", ".0f"),
                             ("fall_deaths", "fall deaths", ".0f"), ("deaths", "deaths", ".0f"),
                             ("goals_fail", "goals failed", ".0f"), ("sec_found", "secrets found", ".1f")):
        rows = [(mb[m].get(key, 0) - ma[m].get(key, 0), m) for m in sorted(set(ma) | set(mb))]
        rows = [r for r in rows if abs(r[0]) > 1e-9]
        rows.sort(key=lambda r: -abs(r[0]))
        if rows:
            print("  %-22s " % label + ", ".join(("%s " + "%+" + spec) % (m, d) for d, m in rows[:nmaps]))

    ca, cb = stuck_categories(A), stuck_categories(B)
    print("\n== stuck events by cause")
    print("  %-26s %8s %8s %8s" % ("cause", "A", "B", "B-A"))
    for c in sorted(set(ca) | set(cb), key=lambda c: -cb.get(c, 0)):
        print("  %-26s %8.0f %8.0f %+8.0f" % (c, ca.get(c, 0), cb.get(c, 0), cb.get(c, 0) - ca.get(c, 0)))

    sa, spa = planfails(A)
    sb, spb = planfails(B)
    print("\n== failed plans: same component %.0f -> %.0f; stranded (different component) %.0f -> %.0f" % (
        sa, sb, sum(spa.values()), sum(spb.values())))
    top = int(opts.get("--stranded", 8))
    for (m, sect, comp), n in sorted(spb.items(), key=lambda kv: -kv[1])[:top]:
        print("  %-6s sect %5d comp %5d   %6.0f (A %.0f)" % (m, sect, comp, n, spa.get((m, sect, comp), 0)))

    if "--count" in opts:
        rx = re.compile(opts["--count"])
        pa, pb = count_regex(A, rx), count_regex(B, rx)
        print("\n== lines matching %r: %.0f -> %.0f" % (opts["--count"], sum(pa.values()), sum(pb.values())))
        rows = sorted(set(pa) | set(pb), key=lambda m: -abs(pb.get(m, 0) - pa.get(m, 0)))
        print("  " + ", ".join("%s %.0f->%.0f" % (m, pa.get(m, 0), pb.get(m, 0)) for m in rows[:nmaps] if pa.get(m, 0) or pb.get(m, 0)))

    if "--pairs" in opts:
        rx = re.compile(opts["--pairs"])
        for name, dirs in (("A", A), ("B", B)):
            tot, on, per = pair_stuck(dirs, rx)
            print("\n== %s: %.0f of %.0f stuck events on pairs named by %r" % (name, on, tot, opts["--pairs"]))
            if per:
                print("  " + ", ".join("%s %.0f" % kv for kv in sorted(per.items(), key=lambda kv: -kv[1])[:nmaps]))


if __name__ == "__main__":
    main()

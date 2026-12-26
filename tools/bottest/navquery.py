#!/usr/bin/env python3
"""Query a bot_nav_dump file: why is the graph cut here?

Usage:
  navquery.py DUMP sect S [S...]   per sector: heights, nodes by height and
                                   component, links out/in by type and the
                                   sector/component at the other end, and
                                   the neighbours' components
  navquery.py DUMP comp C          a component: its sectors, and every link
                                   leaving or entering it
  navquery.py DUMP node N [N...]   one node and all its links
  navquery.py DUMP split [MIN]       how the map's graph falls apart: components
                                   of at least MIN nodes (default 200) with
                                   their spawns, and for each pair of them the
                                   sector borders between them and the links
                                   each way (a border with links one way only,
                                   or none, is where a way is missing)
  navquery.py DUMP path A B [--nolocked]
                                   fewest links from sector A to sector B, as
                                   the links that change sector, type or
                                   flags; --nolocked skips locked and jetpack
                                   links (what a switch detour may use). If B
                                   is not reached, the sectors that were
  navquery.py DUMP diff OTHER [N]  what changed from DUMP to OTHER (same map,
                                   two builds): sectors whose nodes left or
                                   joined the main component, and the N
                                   largest changes in link counts per sector
                                   pair and link type (default 20); then
                                   links whose door, lift or breakable
                                   sector changed (dumps from before this
                                   field was written show -1)
  navquery.py DUMP png S OUT.png [--pad 1024]
                                   render the area round sector S (walls,
                                   nodes, links) with render_nav.py

Make the dump with `bot_nav_dump` in autoexec.cfg (it is written once the map
is built). Run with python3 -I. Nothing is written except OUT.png.
"""
import collections
import importlib.util
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
LINK_TYPES = ["walk", "crouch", "drop", "jump", "swim", "dive", "surface", "teleport", "ride", "jetpack"]
LINK_FLAGS = ["door", "locked", "damage", "lift", "pressjump", "presscrouch", "liftalt", "break"]
NODE_FLAGS = ["crouch", "water", "underwater", "hazard", "portal", "door", "lift", "spawn", "teleporter", "liftalt", "deadly", "float"]


def flags(v, names):
    out = [n for i, n in enumerate(names) if v & (1 << i)]
    if v & (1 << 15) and names is NODE_FLAGS:
        out.append("orphan")
    return "|".join(out) or "-"


class Dump:
    def __init__(self, path):
        self.sectors, self.nodes, self.walls = {}, {}, []
        self.out = collections.defaultdict(list)
        self.inc = collections.defaultdict(list)
        for line in open(path):
            p = line.split()
            if not p:
                continue
            t, v = p[0], [int(x) for x in p[1:]]
            if t == "S":
                self.sectors[v[0]] = dict(lotag=v[1], hitag=v[2], floorz=v[3], ceilz=v[4])
            elif t == "W":
                self.walls.append(v)  # x1 y1 x2 y2 red sect next cstat
            elif t == "N":
                self.nodes[v[0]] = dict(x=v[1], y=v[2], z=v[3], sect=v[4], flags=v[5], comp=v[7],
                                        trap=v[8] if len(v) > 8 else -1, frame=v[9] if len(v) > 9 else -1)
            elif t == "L":
                l = dict(frm=v[0], to=v[1], type=v[2], flags=v[3], cost=v[4], swing=v[5] if len(v) > 5 else -1,
                         lsect=v[6] if len(v) > 6 else -1)
                self.out[v[0]].append(l)
                self.inc[v[1]].append(l)
        self.by_sect = collections.defaultdict(list)
        for i, n in self.nodes.items():
            self.by_sect[n["sect"]].append(i)
        comps = collections.Counter(n["comp"] for n in self.nodes.values())
        self.main = comps.most_common(1)[0][0] if comps else -1
        self.neigh = collections.defaultdict(set)
        for w in self.walls:
            if w[6] >= 0:
                self.neigh[w[5]].add(w[6])

    def comp_name(self, c):
        return "%d%s" % (c, " (main)" if c == self.main else "")

    def link_str(self, l, other):
        n = self.nodes.get(other, {})
        return "%s%s%s -> node %d sect %s comp %s z %s cost %d%s" % (
            LINK_TYPES[l["type"]] if l["type"] < len(LINK_TYPES) else l["type"],
            "" if not l["flags"] else "[" + flags(l["flags"], LINK_FLAGS) + "]",
            "@%d" % l["lsect"] if l["lsect"] >= 0 else "", other, n.get("sect"), n.get("comp"), n.get("z"), l["cost"],
            " (blocked while swing door or bridge %d is moved)" % l["swing"] if l["swing"] >= 0 else "")


def sect_report(d, s):
    sec = d.sectors.get(s)
    if sec is None:
        print("sector %d: not in dump" % s)
        return
    nodes = d.by_sect.get(s, [])
    print("== sector %d lotag %d hitag %d floorz %d ceilz %d (height %d), %d nodes" % (
        s, sec["lotag"], sec["hitag"], sec["floorz"], sec["ceilz"], (sec["floorz"] - sec["ceilz"]) >> 8, len(nodes)))
    lv = collections.Counter((d.nodes[i]["z"], d.nodes[i]["comp"], d.nodes[i]["flags"]) for i in nodes)
    for (z, c, f), n in sorted(lv.items()):
        print("   %4d nodes at z %d (%+d units vs floor, + = lower), comp %s, flags %s" % (n, z, (z - sec["floorz"]) >> 8, d.comp_name(c), flags(f, NODE_FLAGS)))
    for title, table, key in (("out", d.out, "to"), ("in", d.inc, "frm")):
        agg = collections.Counter()
        for i in nodes:
            for l in table.get(i, []):
                other = d.nodes[l[key]]
                if other["sect"] == s:
                    continue
                agg[(LINK_TYPES[l["type"]], flags(l["flags"], LINK_FLAGS), other["sect"], other["comp"])] += 1
        if not agg:
            print("   links %-3s: none to or from other sectors" % title)
        for (t, f, os_, oc), n in sorted(agg.items(), key=lambda kv: -kv[1]):
            print("   links %-3s: %4d %s%s %s sector %d (comp %s)" % (title, n, t, "" if f == "-" else "[" + f + "]",
                                                                    "to" if title == "out" else "from", os_, d.comp_name(oc)))
    for ns in sorted(d.neigh.get(s, ())):
        nn = d.by_sect.get(ns, [])
        comps = collections.Counter(d.nodes[i]["comp"] for i in nn)
        nsec = d.sectors.get(ns, {})
        print("   neighbour %d (floorz %s, height %s): %d nodes, comps %s" % (
            ns, nsec.get("floorz"), (nsec["floorz"] - nsec["ceilz"]) >> 8 if nsec else "?", len(nn),
            ", ".join("%s x%d" % (d.comp_name(c), k) for c, k in comps.most_common(4)) or "-"))


def comp_report(d, c):
    nodes = [i for i, n in d.nodes.items() if n["comp"] == c]
    sects = collections.Counter(d.nodes[i]["sect"] for i in nodes)
    print("== component %s: %d nodes in %d sectors: %s" % (d.comp_name(c), len(nodes), len(sects),
                                                        ", ".join("%d x%d" % kv for kv in sects.most_common(12))))
    members = set(nodes)
    for title, table, key in (("leaving", d.out, "to"), ("entering", d.inc, "frm")):
        agg = collections.Counter()
        for i in nodes:
            for l in table.get(i, []):
                if l[key] in members:
                    continue
                o = d.nodes[l[key]]
                agg[(LINK_TYPES[l["type"]], flags(l["flags"], LINK_FLAGS), d.nodes[i]["sect"], o["sect"], o["comp"])] += 1
        print("   links %s: %s" % (title, "none" if not agg else ""))
        for (t, f, a, b, oc), n in sorted(agg.items(), key=lambda kv: -kv[1])[:20]:
            print("     %4d %s%s sector %d %s sector %d (comp %s)" % (n, t, "" if f == "-" else "[" + f + "]", a,
                                                                 "->" if title == "leaving" else "<-", b, d.comp_name(oc)))


def node_report(d, i):
    n = d.nodes.get(i)
    if n is None:
        print("node %d: not in dump" % i)
        return
    print("== node %d at %d %d %d sect %d comp %s flags %s" % (i, n["x"], n["y"], n["z"], n["sect"], d.comp_name(n["comp"]), flags(n["flags"], NODE_FLAGS)))
    for l in d.out.get(i, []):
        print("   out " + d.link_str(l, l["to"]))
    for l in d.inc.get(i, []):
        print("   in  " + d.link_str(l, l["frm"]))


def path_report(d, a, b, nolocked):
    """Fewest links from sector A (any node) to sector B, as a sector
    sequence; with nolocked, without locked or jetpack links (what a switch
    detour may use). If B is not reached, the sectors that were."""
    locked = 1 << LINK_FLAGS.index("locked")
    jet = LINK_TYPES.index("jetpack")
    prev = {}
    queue = collections.deque()
    for i in sorted(d.by_sect.get(a, [])):
        prev[i] = None
        queue.append(i)
    hit = None
    while queue:
        v = queue.popleft()
        if d.nodes[v]["sect"] == b:
            hit = v
            break
        for l in d.out.get(v, []):
            if nolocked and (l["flags"] & locked or l["type"] == jet):
                continue
            if l["to"] not in prev:
                prev[l["to"]] = (v, l)
                queue.append(l["to"])
    label = "sect %d -> sect %d%s" % (a, b, " (no locked or jetpack links)" if nolocked else "")
    if hit is None:
        seen = collections.Counter(d.nodes[i]["sect"] for i in prev)
        print("%s: not reached; %d nodes in %d sectors reached: %s" % (
            label, len(prev), len(seen), " ".join(str(s) for s in sorted(seen))))
        return
    steps = []
    v = hit
    while prev[v] is not None:
        u, l = prev[v]
        steps.append((u, v, l))
        v = u
    steps.reverse()
    print("%s: %d links" % (label, len(steps)))
    last = None
    for u, v, l in steps:
        su, sv = d.nodes[u]["sect"], d.nodes[v]["sect"]
        if su != sv or l["type"] != 0 or l["flags"]:
            print("  node %d sect %d: %s" % (u, su, d.link_str(l, v)))
        last = v


def split_report(d, minsize):
    size = collections.Counter(n["comp"] for n in d.nodes.values())
    big = {c for c, k in size.items() if k >= minsize}
    spawns = collections.Counter(n["comp"] for n in d.nodes.values() if n["flags"] & (1 << 7))
    sect_comps = collections.defaultdict(collections.Counter)
    for n in d.nodes.values():
        sect_comps[n["sect"]][n["comp"]] += 1
    print("== %d nodes; components with >= %d nodes:" % (len(d.nodes), minsize))
    for c in sorted(big, key=lambda c: -size[c]):
        sects = collections.Counter(n["sect"] for n in d.nodes.values() if n["comp"] == c)
        print("   comp %s: %d nodes, %d spawns, sectors %s" % (d.comp_name(c), size[c], spawns.get(c, 0),
                                                            ", ".join(str(s_) for s_, _ in sects.most_common(6))))
    small = sum(k for c, k in size.items() if c not in big)
    print("   (%d nodes in %d smaller components; %d spawns there)" % (small, len(size) - len(big), sum(v for c, v in spawns.items() if c not in big)))
    # Links between big components, by sector pair.
    cross = collections.Counter()
    for frm, ls in d.out.items():
        ca = d.nodes[frm]["comp"]
        for l in ls:
            cb = d.nodes[l["to"]]["comp"]
            if ca != cb and ca in big and cb in big:
                cross[(ca, cb, d.nodes[frm]["sect"], d.nodes[l["to"]]["sect"])] += 1
    # Sector borders between big components (directly, or through a node-less sector).
    borders = collections.defaultdict(set)
    def comps_of(s_):
        return {c for c in sect_comps.get(s_, {}) if c in big}
    for s_ in list(sect_comps):
        for ns in d.neigh.get(s_, ()):
            via = [ns] if sect_comps.get(ns) else [t for t in d.neigh.get(ns, ()) if t != s_ and sect_comps.get(t)]
            for t in via:
                for ca in comps_of(s_):
                    for cb in comps_of(t):
                        if ca != cb:
                            borders[(min(ca, cb), max(ca, cb))].add((s_, t, ns if t != ns else -1))
    for (ca, cb), bs in sorted(borders.items(), key=lambda kv: -len(kv[1])):
        ab = sum(v for k, v in cross.items() if k[0] == ca and k[1] == cb)
        ba = sum(v for k, v in cross.items() if k[0] == cb and k[1] == ca)
        print("== comp %s <-> comp %s: links %d -> / %d <-, %d sector borders" % (d.comp_name(ca), d.comp_name(cb), ab, ba, len(bs)))
        shown = 0
        for s_, t, via in sorted(bs):
            if s_ > t or shown >= 12:
                continue
            sa, sb = d.sectors[s_], d.sectors[t]
            print("     sect %5d (floorz %7d) %s sect %5d (floorz %7d)%s" % (
                s_, sa["floorz"], "--" if via < 0 else "-[%d]-" % via, t, sb["floorz"],
                "" if via < 0 else "  via node-less %d (floorz %d, height %d)" % (via, d.sectors[via]["floorz"], (d.sectors[via]["floorz"] - d.sectors[via]["ceilz"]) >> 8)))
            shown += 1


def png(d, s, out, pad, path):
    xs, ys = [], []
    for w in d.walls:
        if w[5] == s:
            xs += [w[0], w[2]]
            ys += [w[1], w[3]]
    if not xs:
        print("sector %d has no walls in the dump" % s)
        return
    spec = importlib.util.spec_from_file_location("render_nav", HERE / "render_nav.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    sys.argv = ["render_nav.py", path, out, "--links", "--crop", str(min(xs) - pad), str(min(ys) - pad), str(max(xs) + pad), str(max(ys) + pad), "--size", "1600"]
    mod.main()
    print("wrote %s" % out)


def diff_report(d, e, top):
    """Main-component membership and link counts, DUMP (d) against OTHER (e)."""
    left, joined = collections.Counter(), collections.Counter()
    for i, n in d.nodes.items():
        m = e.nodes.get(i)
        if m is None or m["sect"] != n["sect"]:
            continue
        was, now = n["comp"] == d.main, m["comp"] == e.main
        if was and not now:
            left[n["sect"]] += 1
        elif now and not was:
            joined[n["sect"]] += 1
    print("== main component: %d -> %d nodes" % (
        sum(1 for n in d.nodes.values() if n["comp"] == d.main), sum(1 for n in e.nodes.values() if n["comp"] == e.main)))
    for name, c in (("left main", left), ("joined main", joined)):
        if c:
            print("   %s: %s" % (name, ", ".join("sect %d x%d" % kv for kv in c.most_common(12))))

    def counts(x):
        c = collections.Counter()
        for frm, ls in x.out.items():
            fs = x.nodes.get(frm, {}).get("sect")
            for l in ls:
                ts = x.nodes.get(l["to"], {}).get("sect")
                c[(fs, ts, l["type"])] += 1
        return c
    ca, cb = counts(d), counts(e)
    ch = sorted(((cb[k] - ca[k], k) for k in set(ca) | set(cb) if cb[k] != ca[k]), key=lambda t: (-abs(t[0]), t[1]))
    print("== link changes (sector -> sector, type: before -> after)")
    for delta, (fs, ts, t) in ch[:top]:
        print("   %5s -> %-5s %-8s %4d -> %-4d (%+d)" % (fs, ts, LINK_TYPES[t] if t < len(LINK_TYPES) else t, ca[(fs, ts, t)], cb[(fs, ts, t)], delta))

    # Same link (node numbers match), different door/lift/breakable sector.
    sc = collections.Counter()
    for frm, ls in d.out.items():
        if e.nodes.get(frm, {}).get("sect") != d.nodes[frm]["sect"]:
            continue
        other = {l["to"]: l for l in e.out.get(frm, [])}
        for l in ls:
            m = other.get(l["to"])
            if m is not None and m["lsect"] != l["lsect"]:
                sc[(d.nodes[frm]["sect"], d.nodes.get(l["to"], {}).get("sect"), l["lsect"], m["lsect"])] += 1
    if sc:
        print("== link sector changes (sector -> sector, link sector: before -> after)")
        for (fs, ts, x, y), c in sc.most_common(top):
            print("   %5s -> %-5s %5d -> %-5d x%d" % (fs, ts, x, y, c))


def main():
    a = sys.argv[1:]
    if len(a) < 2 or (len(a) < 3 and a[1] != "split"):
        print(__doc__)
        sys.exit(1)
    d = Dump(a[0])
    cmd = a[1]
    if cmd == "sect":
        for s in a[2:]:
            sect_report(d, int(s))
    elif cmd == "comp":
        comp_report(d, int(a[2]))
    elif cmd == "node":
        for i in a[2:]:
            node_report(d, int(i))
    elif cmd == "split":
        split_report(d, int(a[2]) if len(a) > 2 else 200)
    elif cmd == "path":
        path_report(d, int(a[2]), int(a[3]), "--nolocked" in a)
    elif cmd == "diff":
        diff_report(d, Dump(a[2]), int(a[3]) if len(a) > 3 else 20)
    elif cmd == "png":
        pad = int(a[a.index("--pad") + 1]) if "--pad" in a else 1024
        png(d, int(a[2]), a[3], pad, a[0])
    else:
        print(__doc__)
        sys.exit(1)


if __name__ == "__main__":
    main()

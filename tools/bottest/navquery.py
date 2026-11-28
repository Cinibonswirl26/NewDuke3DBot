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
NODE_FLAGS = ["crouch", "water", "underwater", "hazard", "portal", "door", "lift", "spawn", "teleporter", "liftalt", "deadly"]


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
                self.nodes[v[0]] = dict(x=v[1], y=v[2], z=v[3], sect=v[4], flags=v[5], comp=v[7])
            elif t == "L":
                l = dict(frm=v[0], to=v[1], type=v[2], flags=v[3], cost=v[4])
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
        return "%s%s -> node %d sect %s comp %s z %s cost %d" % (
            LINK_TYPES[l["type"]] if l["type"] < len(LINK_TYPES) else l["type"],
            "" if not l["flags"] else "[" + flags(l["flags"], LINK_FLAGS) + "]", other, n.get("sect"), n.get("comp"), n.get("z"), l["cost"])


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


def main():
    a = sys.argv[1:]
    if len(a) < 3:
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
    elif cmd == "png":
        pad = int(a[a.index("--pad") + 1]) if "--pad" in a else 1024
        png(d, int(a[2]), a[3], pad, a[0])
    else:
        print(__doc__)
        sys.exit(1)


if __name__ == "__main__":
    main()

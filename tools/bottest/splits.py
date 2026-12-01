#!/usr/bin/env python3
"""Census of the regions the bot graph splits a map into, and what each needs.

Usage: splits.py SWEEP_DIR GRP [--maps E1L2,E2L2] [--min 200] [--detail]

SWEEP_DIR holds <map>.nav dumps (logsweep.sh with DUMP=1). For every graph
component outside the main one that has a spawn point or at least --min
nodes, it lists the links to and from the main component and labels the
region from the map data (its sectors, the node-less sectors next to them,
and the sectors on its border):
  platform   moving sectors (SE0 rotating, SE6/SE14 subway, SE30 train) or
             floating ones (SE29)
  underwater water sectors (lotag 1 or 2)
  puzzle     touchplates, activators, master switches, SE31/SE32 movers
  lift       lift sectors (lotag 15-19)
  door       door sectors (lotag 20-26) on the border
  jetpack    jetpack links lead out of or into the region
  high       a bordering main-component floor more than 48 units above
Then a summary: spawns outside the main component by label.
Run with python3 -I. Nothing is written.
"""
import collections
import importlib.util
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("mapinfo", HERE / "mapinfo.py")
mapinfo = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mapinfo)
spec = importlib.util.spec_from_file_location("navquery", HERE / "navquery.py")
navquery = importlib.util.module_from_spec(spec)
spec.loader.exec_module(navquery)

PLATFORM_SE = {0, 6, 14, 29, 30}
PUZZLE_PIC = {2: "activator", 3: "touchplate", 4: "activator-locked", 8: "masterswitch"}
PUZZLE_SE = {31: "SE31-floor", 32: "SE32-ceiling"}
JETPACK = 9


def census(dump_path, grp_files, mapname, minsize, detail):
    d = navquery.Dump(str(dump_path))
    sectors, walls, sprites = mapinfo.parse_map(grp_files[mapname + ".MAP"])
    by_sect = collections.defaultdict(list)
    for sp in sprites:
        by_sect[sp["sectnum"]].append(sp)
    # Which component is main: the dump flags it (field 7 == 0); navquery keeps comp only.
    main = None
    with open(dump_path) as f:
        for line in f:
            if line.startswith("N "):
                p = line.split()
                if p[7] == "0":
                    main = int(p[8])
                    break
    size = collections.Counter(n["comp"] for n in d.nodes.values())
    spawns = collections.Counter(n["comp"] for n in d.nodes.values() if n["flags"] & (1 << 7))
    sect_comps = collections.defaultdict(set)
    for n in d.nodes.values():
        sect_comps[n["sect"]].add(n["comp"])
    rows = []
    for c, k in size.items():
        if c == main or (k < minsize and not spawns.get(c)):
            continue
        own = {n["sect"] for n in d.nodes.values() if n["comp"] == c}
        area = set(own)
        for s in own:
            for ns in d.neigh.get(s, ()):
                if not sect_comps.get(ns):
                    area.add(ns)
        border = set()
        for s in area:
            for ns in d.neigh.get(s, ()):
                if ns not in area and sect_comps.get(ns):
                    border.add(ns)
        labels = set()
        notes = []
        for s in sorted(area | border):
            lt = sectors[s]["lotag"]
            if lt in (1, 2):
                labels.add("underwater")
            if 15 <= lt <= 19:
                labels.add("lift")
            if 20 <= (lt & 0x3fff) <= 26 and s in border:
                labels.add("door")
            for sp in by_sect.get(s, []):
                if sp["picnum"] == 1 and sp["lotag"] in PLATFORM_SE:
                    labels.add("platform")
                    notes.append("SE%d@%d" % (sp["lotag"], s))
                elif sp["picnum"] == 1 and sp["lotag"] in PUZZLE_SE:
                    labels.add("puzzle")
                    notes.append("%s@%d" % (PUZZLE_SE[sp["lotag"]], s))
                elif sp["picnum"] in PUZZLE_PIC:
                    labels.add("puzzle")
                    notes.append("%s%d@%d" % (PUZZLE_PIC[sp["picnum"]], sp["lotag"], s))
        out_main = in_main = jet = 0
        for frm, ls in d.out.items():
            ca = d.nodes[frm]["comp"]
            for l in ls:
                cb = d.nodes[l["to"]]["comp"]
                if ca == c and cb != c:
                    out_main += (cb == main)
                    jet += (l["type"] == JETPACK)
                elif cb == c and ca != c:
                    in_main += (ca == main)
                    jet += (l["type"] == JETPACK)
        if jet:
            labels.add("jetpack")
        main_floors = [sectors[s]["floorz"] for s in border if main in sect_comps.get(s, ())]
        own_floor = min(sectors[s]["floorz"] for s in own)
        if main_floors and own_floor - min(main_floors) > (48 << 8):
            labels.add("high")
        traps = sum(1 for n in d.nodes.values() if n["comp"] == c and n.get("trap", -1) >= 0)
        rows.append(dict(comp=c, nodes=k, traps=traps, spawns=spawns.get(c, 0), out_main=out_main, in_main=in_main, labels=sorted(labels),
                         sectors=sorted(own)[:8], notes=notes[:6]))
    rows.sort(key=lambda r: (-r["spawns"], -r["nodes"]))
    return rows, size.get(main, 0), sum(spawns.values()), spawns.get(main, 0)


def main():
    args = sys.argv[1:]
    if len(args) < 2:
        print(__doc__)
        sys.exit(1)
    sweep, grp = pathlib.Path(args[0]), args[1]
    maps = None
    minsize = 200
    detail = "--detail" in args
    if "--maps" in args:
        maps = set(args[args.index("--maps") + 1].upper().split(","))
    if "--min" in args:
        minsize = int(args[args.index("--min") + 1])
    files = mapinfo.read_grp(grp)
    by_label = collections.Counter()
    spawn_total = spawn_main = 0
    for nav in sorted(sweep.glob("*.nav")):
        m = nav.stem.upper()
        if maps and m not in maps:
            continue
        rows, main_size, sp_all, sp_main = census(nav, files, m, minsize, detail)
        spawn_total += sp_all
        spawn_main += sp_main
        if not rows:
            continue
        print("== %s: main component %d nodes, %d of %d spawns" % (m, main_size, sp_main, sp_all))
        for r in rows:
            key = "+".join(r["labels"]) or "other"
            by_label[key] += r["spawns"]
            print("   comp %5d: %5d nodes (%d trap), %d spawns, links to main %d / from main %d  [%s]  sectors %s%s" % (
                r["comp"], r["nodes"], r["traps"], r["spawns"], r["out_main"], r["in_main"], key, r["sectors"],
                ("  " + " ".join(r["notes"])) if detail and r["notes"] else ""))
    print("\n== spawns outside the main component: %d of %d" % (spawn_total - spawn_main, spawn_total))
    for k, v in by_label.most_common():
        if v:
            print("   %-40s %d" % (k, v))


if __name__ == "__main__":
    main()

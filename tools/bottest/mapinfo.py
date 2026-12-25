#!/usr/bin/env python3
"""Read Build (v7) maps straight out of DUKE3D.GRP, for debugging bot navigation.

Usage:
  mapinfo.py GRP MAP sect N [N...]   sector tags, heights and the special sprites in it
  mapinfo.py GRP MAP se              every sector effector (SE) with its sector
  mapinfo.py GRP all-se              SE type counts per map, for every map in the GRP
  mapinfo.py GRP MAP remote-doors    door sectors holding an ACTIVATOR or MASTERSWITCH
  mapinfo.py GRP MAP lotag N [N...]  every sprite and wall with that lotag (switches, triggers,
                                     activators), and sectors with it as their hitag (SE channels)

MAP is a name like E1L1. The GRP is read only; nothing is written.
"""
import collections
import struct
import sys

SPECIAL = {1: "SE", 2: "ACTIVATOR", 3: "TOUCHPLATE", 4: "ACTIVATORLOCKED", 5: "MUSICANDSFX", 6: "LOCATORS",
           7: "CYCLER", 8: "MASTERSWITCH", 9: "RESPAWN", 10: "GPSPEED"}
SE_NAMES = {0: "rotate-sector", 1: "rotate-pivot", 2: "earthquake", 3: "random-lights-off", 4: "random-lights",
            6: "subway-engine", 7: "transport", 8: "up-open-door-lights", 9: "down-open-door-lights",
            10: "door-auto-close", 11: "rotating-door", 12: "light-switch", 13: "c-9-explosive", 14: "subway-car",
            15: "slide-door", 16: "rotate-reactor", 17: "elevator-transport", 18: "incremental-elevator",
            19: "explosion-lowers-ceiling", 20: "stretch", 21: "drop-floor", 22: "teeth-door", 23: "one-way-teleport",
            24: "conveyor", 25: "engine", 26: "conveyor-z", 27: "demo-cam", 28: "lightning", 29: "float",
            30: "two-way-train", 31: "floor-rise", 32: "ceiling-fall", 33: "earthquake-debris", 34: "conveyor2",
            35: "ceiling-rise", 36: "spawn-shot", 49: "point-light", 50: "spot-light"}
DOOR_LOTAGS = {20: "ceiling-door", 21: "floor-door", 22: "split-door", 23: "swing-door", 25: "slide-door",
               26: "split-st-door", 27: "stretch", 29: "teeth-door", 30: "rotate-rise-bridge", 31: "two-way-train"}


def read_grp(path):
    data = open(path, "rb").read()
    assert data[:12] == b"KenSilverman", "not a GRP"
    (n,) = struct.unpack_from("<i", data, 12)
    off = 16 + 16 * n
    files = {}
    for i in range(n):
        name, size = struct.unpack_from("<12si", data, 16 + 16 * i)
        files[name.split(b"\0")[0].decode("ascii", "replace").upper()] = data[off:off + size]
        off += size
    return files


def parse_map(buf):
    (ver,) = struct.unpack_from("<i", buf, 0)
    assert ver == 7, "map version %d" % ver
    o = 4 + 12 + 2 + 2
    (ns,) = struct.unpack_from("<H", buf, o); o += 2
    sectors = []
    for i in range(ns):
        v = struct.unpack_from("<hhiiHHhhbBBBhhbBBBBBhhh", buf, o); o += 40
        sectors.append(dict(wallptr=v[0], wallnum=v[1], ceilingz=v[2], floorz=v[3], ceilingstat=v[4], floorstat=v[5], ceilingheinum=v[7], floorheinum=v[13], lotag=v[20], hitag=v[21], extra=v[22]))
    (nw,) = struct.unpack_from("<H", buf, o); o += 2
    walls = []
    for i in range(nw):
        v = struct.unpack_from("<iihhhHhhbBBBBBhhh", buf, o); o += 32
        walls.append(dict(x=v[0], y=v[1], point2=v[2], nextwall=v[3], nextsector=v[4], cstat=v[5], picnum=v[6], overpicnum=v[7], shade=v[8], pal=v[9], lotag=v[14], hitag=v[15]))
    (nsp,) = struct.unpack_from("<H", buf, o); o += 2
    sprites = []
    for i in range(nsp):
        v = struct.unpack_from("<iiiHhbBBBBBbbhhhhhhhhhh", buf, o); o += 44
        sprites.append(dict(i=i, x=v[0], y=v[1], z=v[2], cstat=v[3], picnum=v[4], xrepeat=v[9], yrepeat=v[10], sectnum=v[13], ang=v[15], lotag=v[20], hitag=v[21], pal=v[6], extra=v[22]))
    return sectors, walls, sprites


def sprite_desc(s):
    name = SPECIAL.get(s["picnum"], "pic%d" % s["picnum"])
    if s["picnum"] == 1:
        name += "%d(%s)" % (s["lotag"], SE_NAMES.get(s["lotag"], "?"))
        return "%s hi %d" % (name, s["hitag"])
    return "%s lo %d hi %d" % (name, s["lotag"], s["hitag"])


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return
    files = read_grp(sys.argv[1])
    if sys.argv[2] == "all-se":
        total = collections.Counter()
        for name in sorted(f for f in files if f.endswith(".MAP")):
            _, _, sprites = parse_map(files[name])
            c = collections.Counter(s["lotag"] for s in sprites if s["picnum"] == 1)
            total.update(c)
            print(name, " ".join("%d:%d" % kv for kv in sorted(c.items())))
        print("TOTAL", " ".join("%d(%s):%d" % (k, SE_NAMES.get(k, "?"), v) for k, v in sorted(total.items())))
        return

    sectors, walls, sprites = parse_map(files[sys.argv[2].upper() + ".MAP"])
    by_sect = collections.defaultdict(list)
    for s in sprites:
        by_sect[s["sectnum"]].append(s)
    cmd = sys.argv[3]
    if cmd == "sect":
        for n in map(int, sys.argv[4:]):
            s = sectors[n]
            neigh = sorted({walls[w]["nextsector"] for w in range(s["wallptr"], s["wallptr"] + s["wallnum"]) if walls[w]["nextsector"] >= 0})
            print("sect %d lotag %d (%s) hitag %d height %d floorz %d neighbours %s" % (
                n, s["lotag"], DOOR_LOTAGS.get(s["lotag"] & 0x3fff, "-"), s["hitag"], (s["floorz"] - s["ceilingz"]) >> 8, s["floorz"], neigh))
            for sp in by_sect[n]:
                if sp["picnum"] <= 10:
                    print("   spr %d %s at %d %d" % (sp["i"], sprite_desc(sp), sp["x"], sp["y"]))
    elif cmd == "se":
        for sp in sprites:
            if sp["picnum"] == 1:
                sec = sectors[sp["sectnum"]]
                print("spr %d sect %d (lotag %d) %s at %d %d" % (sp["i"], sp["sectnum"], sec["lotag"], sprite_desc(sp), sp["x"], sp["y"]))
    elif cmd == "lotag":
        want = set(map(int, sys.argv[4:]))
        for sp in sprites:
            if sp["lotag"] in want:
                print("spr %d sect %d %s pic %d at %d %d" % (sp["i"], sp["sectnum"], sprite_desc(sp), sp["picnum"], sp["x"], sp["y"]))
        for n, s in enumerate(sectors):
            for w in range(s["wallptr"], s["wallptr"] + s["wallnum"]):
                if walls[w]["lotag"] in want:
                    print("wall %d sect %d lo %d hi %d pic %d at %d %d next %d" % (
                        w, n, walls[w]["lotag"], walls[w]["hitag"], walls[w]["picnum"], walls[w]["x"], walls[w]["y"], walls[w]["nextsector"]))
            if s["hitag"] in want:
                print("sect %d lotag %d hitag %d" % (n, s["lotag"], s["hitag"]))
    elif cmd == "remote-doors":
        for n, s in enumerate(sectors):
            lt = s["lotag"] & 0x3fff
            if lt in DOOR_LOTAGS:
                rem = [sp for sp in by_sect[n] if sp["picnum"] in (2, 8)]
                if rem:
                    print("sect %d %s%s: %s" % (n, DOOR_LOTAGS[lt], " LOCKED" if s["lotag"] & 16384 else "", ", ".join(sprite_desc(r) for r in rem)))


if __name__ == "__main__":
    main()

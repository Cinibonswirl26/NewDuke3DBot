#!/usr/bin/env python3
"""Which sprites block bots: count STUCK events whose STUCKC line names a sprite.

Usage: python3 -I tools/bottest/clipsprites.py GRP LOGDIR [LOGDIR...] [--top N]

LOGDIR holds logsweep.sh logs (bot_debug 1), one MAP.log per map. The sprite
number in STUCKC is a runtime index; map sprites keep their MAP-file index, so
their picnum is read from the GRP. Sprites spawned during play (index beyond
the map's) show as "spawned". Picnum names come from names.h.
"""
import collections
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import mapinfo  # noqa: E402

CLIP = re.compile(r"STUCKC p\d+ clip \d+ -> .*\(sprite (\d+)\)")
NAMES = pathlib.Path(__file__).resolve().parents[2] / "source/netduke32/src/names.h"


def picnames():
    names = {}
    for line in NAMES.read_text(errors="replace").splitlines():
        m = re.match(r"#define (\w+) (\d+)\s*$", line)
        if m:
            names.setdefault(int(m.group(2)), m.group(1))
    return names


def main():
    args = sys.argv[1:]
    top = 15
    if "--top" in args:
        i = args.index("--top")
        top = int(args[i + 1])
        del args[i:i + 2]
    if len(args) < 2:
        print(__doc__)
        sys.exit(1)
    files = mapinfo.read_grp(args[0])
    names = picnames()
    by_pic, by_sprite = collections.Counter(), collections.Counter()
    for d in args[1:]:
        for log in sorted(pathlib.Path(d).glob("*.log")):
            m = log.stem.upper()
            if m + ".MAP" not in files:
                continue
            _, _, sprites = mapinfo.parse_map(files[m + ".MAP"])
            for line in log.open(errors="replace"):
                g = CLIP.search(line)
                if not g:
                    continue
                i = int(g.group(1))
                pic = sprites[i]["picnum"] if i < len(sprites) else -1
                name = names.get(pic, str(pic)) if pic >= 0 else "spawned"
                by_pic[name] += 1
                by_sprite[(m, i, name)] += 1
    print("stuck events by blocking sprite type")
    for k, v in by_pic.most_common(top):
        print("  %-20s %5d" % (k, v))
    print("worst sprites (map, sprite, type)")
    for (m, i, name), v in by_sprite.most_common(top):
        print("  %-6s %5d %-20s %5d" % (m, i, name, v))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Tie STUCK events to the kind of link the bot was on, using a nav dump.

Usage: stucklinks.py NAVDIR LOGDIR [LOGDIR...] [--maps E1L1,E2L4] [--examples N]

NAVDIR holds <map>.nav dumps (logsweep.sh DUMP=1, or a folder of
bot_nav_dump files named by map). Each STUCK line names the waypoint node
the bot was heading to and the link type into it; the dump gives that
node's flags and the flags of the node before it on the link. Counts are
split into link type x (crouch node at either end or not), so a change
that adds walk links into crawl spaces shows up as "walk, crouch node".
"""
import collections
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import navquery  # noqa: E402

STUCK = re.compile(r"STUCK p(\d+) pos (-?\d+) (-?\d+) (-?\d+) sect (-?\d+) -> wp (\d+)/(\d+) node (-?\d+) .*? type (\d+) ")
TYPES = navquery.LINK_TYPES if hasattr(navquery, "LINK_TYPES") else {}
CROUCH = 1 << 0  # NNF_CROUCH, see bot_nav.h


def crouch_bit():
    flags = getattr(navquery, "NODE_FLAGS", None)
    if isinstance(flags, dict):
        for k, v in flags.items():
            if v == "crouch":
                return k
    if isinstance(flags, (list, tuple)):
        for i, v in enumerate(flags):
            if v == "crouch":
                return 1 << i
    return CROUCH


def main(argv):
    opts, args, i = {}, [], 0
    while i < len(argv):
        if argv[i] in ("--maps", "--examples"):
            if i + 1 >= len(argv):
                print(__doc__)
                return 2
            opts[argv[i]] = argv[i + 1]
            i += 2
        else:
            args.append(argv[i])
            i += 1
    if len(args) < 2:
        print(__doc__)
        return 2
    navdir, logdirs = pathlib.Path(args[0]), [pathlib.Path(a) for a in args[1:]]
    maps = set(opts["--maps"].split(",")) if "--maps" in opts else None
    nex = int(opts.get("--examples", "0"))
    cbit = crouch_bit()

    total = collections.Counter()
    examples = collections.defaultdict(list)
    dumps = {}
    for d in logdirs:
        for log in sorted(d.glob("*.log")):
            m = log.stem
            if maps and m not in maps:
                continue
            nav = navdir / (m + ".nav")
            if not nav.exists():
                continue
            if m not in dumps:
                dumps[m] = navquery.Dump(str(nav))
            dump = dumps[m]
            for line in log.read_text(errors="replace").splitlines():
                mt = STUCK.search(line)
                if not mt:
                    continue
                node, ltype = int(mt.group(8)), int(mt.group(9))
                n = dump.nodes.get(node)
                if n is None:
                    total[(m, "?", "?")] += 1
                    continue
                crouchy = bool(n["flags"] & cbit)
                # Any link into this node from a crouch node of the same type.
                if not crouchy:
                    crouchy = any(dump.nodes[l["frm"]]["flags"] & cbit for l in dump.inc.get(node, []) if l["type"] == ltype and l["frm"] in dump.nodes)
                tname = TYPES[ltype] if isinstance(TYPES, (list, tuple)) and ltype < len(TYPES) else TYPES.get(ltype, str(ltype)) if isinstance(TYPES, dict) else str(ltype)
                key = (tname, "crouch node" if crouchy else "-")
                total[key] += 1
                total[(m,) + key] += 1
                if len(examples[key]) < nex:
                    examples[key].append("%s %s" % (m, line.split("INFO|")[-1].strip()[:150]))

    print("%-10s %-12s %6s" % ("link", "nodes", "stuck"))
    for key, c in sorted(((k, v) for k, v in total.items() if len(k) == 2), key=lambda kv: -kv[1]):
        print("%-10s %-12s %6d" % (key[0], key[1], c))
    walkc = sorted(((k[0], v) for k, v in total.items() if len(k) == 3 and k[1] == "walk" and k[2] == "crouch node"), key=lambda kv: -kv[1])
    if walkc:
        print("\nwalk links at crouch nodes, by map: " + ", ".join("%s %d" % kv for kv in walkc[:12]))
    for key, ex in examples.items():
        print("\n%s / %s:" % key)
        for e in ex:
            print("  " + e)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

#!/usr/bin/env python3
"""Render a bot_nav_dump file to a PNG for inspection.

Usage: render_nav.py navdump.txt out.png [--links] [--crop x0 y0 x1 y1] [--size 2000]

Colours: white walls, red portals (dim); nodes green = main component,
magenta = not in main component, red = orphan; yellow = spawns,
cyan circle = reachable item, red circle = unreachable item.
"""
import sys
from PIL import Image, ImageDraw

LINK_COLOURS = {
    0: (40, 120, 40),     # walk
    1: (40, 160, 160),    # crouch
    2: (200, 140, 40),    # drop
    3: (240, 240, 60),    # jump
    4: (60, 90, 220),     # swim
    5: (60, 200, 255),    # dive
    6: (60, 200, 255),    # surface
    7: (255, 80, 255),    # teleport
    8: (255, 255, 255),   # ride
    9: (255, 120, 0),     # jetpack
}


def main():
    args = sys.argv[1:]
    src, out = args[0], args[1]
    draw_links = "--links" in args
    size = int(args[args.index("--size") + 1]) if "--size" in args else 2000
    crop = None
    if "--crop" in args:
        i = args.index("--crop")
        crop = tuple(int(v) for v in args[i + 1:i + 5])

    walls, nodes, links, spawns, items = [], {}, [], [], []
    with open(src) as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            t, v = p[0], [int(x) for x in p[1:]]
            if t == "W":
                walls.append(v)
            elif t == "N":
                nodes[v[0]] = v[1:]
            elif t == "L":
                links.append(v)
            elif t == "P":
                spawns.append(v)
            elif t == "I":
                items.append(v)

    if crop:
        x0, y0, x1, y1 = crop
    else:
        xs = [w[0] for w in walls] + [w[2] for w in walls]
        ys = [w[1] for w in walls] + [w[3] for w in walls]
        x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    span = max(x1 - x0, y1 - y0, 1)
    scale = (size - 20) / span

    def P(x, y):
        return (10 + (x - x0) * scale, 10 + (y - y0) * scale)

    img = Image.new("RGB", (size, size), (0, 0, 0))
    d = ImageDraw.Draw(img)

    for w in walls:
        d.line([P(w[0], w[1]), P(w[2], w[3])], fill=(90, 30, 30) if w[4] else (200, 200, 200), width=1)

    if draw_links:
        for a, b, typ, flags, cost, *_ in links:
            na, nb = nodes[a], nodes[b]
            d.line([P(na[0], na[1]), P(nb[0], nb[1])], fill=LINK_COLOURS.get(typ, (128, 128, 128)), width=1)

    for i, (x, y, z, sect, flags, comp, *_rest) in nodes.items():
        if flags & (1 << 15):
            col = (255, 0, 0)
        elif comp == 0:
            col = (0, 255, 0)
        else:
            col = (255, 0, 255)
        px, py = P(x, y)
        d.point((px, py), fill=col)
        if scale > 0.05:
            d.rectangle([px - 1, py - 1, px + 1, py + 1], fill=col)

    for x, y, z, sect in spawns:
        px, py = P(x, y)
        d.ellipse([px - 6, py - 6, px + 6, py + 6], outline=(255, 255, 0), width=2)

    for x, y, z, sect, node in items:
        px, py = P(x, y)
        ok = node >= 0 and nodes[node][5] == 0
        d.ellipse([px - 4, py - 4, px + 4, py + 4], outline=(0, 255, 255) if ok else (255, 40, 40), width=2)

    img.save(out)
    print("wrote", out, "nodes", len(nodes), "links", len(links))


if __name__ == "__main__":
    main()

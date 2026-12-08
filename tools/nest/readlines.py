#!/usr/bin/env python3
"""Read barcoded history lines (tools: /tmp/nest-bar.sh) off a screenshot:
prints the line numbers visible, top to bottom, with their pixel y."""
import sys

def load(p):
    d = open(p, 'rb').read()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

def read(path):
    w, h, px = load(path)
    bg = px[(h // 2 * w + w - 300) * 3:(h // 2 * w + w - 300) * 3 + 3]
    ink = lambda x, y: sum(abs(px[(y * w + x) * 3 + k] - bg[k]) for k in range(3)) > 120
    # the grid: find the sync block's column (leftmost long inked run in many rows)
    xs = [x for x in range(0, 120) if sum(ink(x, y) for y in range(100, h - 100, 7)) > 20]
    if not xs: return []
    x0 = xs[0]
    # cell width from the sync block's run
    run = 0
    y_probe = next((y for y in range(100, h - 100) if ink(x0 + 2, y)), None)
    if y_probe is None: return []
    while x0 + run < w and ink(x0 + run, y_probe): run += 1
    cw = max(run, 1)                       # one cell wide
    # full blocks touch vertically; the text after the bits ("line N") has
    # gaps between lines: its ink bands are the lines
    tx0 = x0 + 2 * cw + 20 * cw + 2 * cw
    text = [any(ink(x, y) for x in range(tx0, min(w, tx0 + 8 * cw), 2)) for y in range(h)]
    lines, y = [], 0
    while y < h:
        if text[y] and ink(x0 + cw // 2, y):
            y1 = y
            while y1 < h and text[y1]: y1 += 1
            ym = (y + y1) // 2
            n = 0
            for bit in range(10):
                cx = x0 + 2 * cw + bit * 2 * cw + cw
                n = n * 2 + (1 if ink(cx, ym) else 0)
            if y1 - y >= 4: lines.append((y, n))
            y = y1
        y += 1
    return lines

for p in sys.argv[1:]:
    ls = read(p)
    if ls:
        print(f"{p.split('/')[-1]}: {len(ls)} barcoded lines, top line {ls[0][1]} at y={ls[0][0]}, bottom line {ls[-1][1]}")
    else:
        print(f"{p.split('/')[-1]}: no barcoded lines")

def position(path):
    ls = read(path)
    if len(ls) < 4: return None
    ys = [y for y, _ in ls[:10]]
    ch = (ys[-1] - ys[0]) / (len(ys) - 1)
    return ls[0][1] * ch - ls[0][0], ch   # content scroll position in pixels

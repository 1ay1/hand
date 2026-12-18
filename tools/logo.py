#!/usr/bin/env python3
# tools/logo.py -- hand's marks, drawn from the pixel font hand.xibe.ai's
# terminal page prints (curl hand.xibe.ai; the site's scripts/terminal.mjs
# keeps the same glyphs as half blocks):
#   res/hand.svg       the app icon: a pixel h and a cursor on a dark tile
#   res/wordmark.svg   the logo: "hand" in pixels, teal to blue
# tools/release_icons.sh cuts the .icns, .ico and Linux PNG from res/hand.svg;
# mayag's hand_mark (include/mayag/widget/marks.hpp) draws the icon in the app.
import os

GLYPHS = {   # 6 x 8 pixels; the x-height starts at row 3
    "h": ["XX....", "XX....", "XX....", "XXXXXX", "XX..XX", "XX..XX", "XX..XX", "XX..XX"],
    "a": ["......", "......", "......", "XXXXXX", "....XX", ".XXXXX", "XX..XX", "XXXXXX"],
    "n": ["......", "......", "......", "XXXXXX", "XX..XX", "XX..XX", "XX..XX", "XX..XX"],
    "d": ["....XX", "....XX", "....XX", "XXXXXX", "XX..XX", "XX..XX", "XX..XX", "XXXXXX"],
}
TEAL, BLUE = "#74e6d2", "#3f9edb"   # the site's gradient
TILE = "#151a21"                    # a terminal's dark paper


def pixels(word, gap=1):
    """The lit pixels of word, letters gap pixels apart, and its width."""
    out, x0 = [], 0
    for ch in word:
        out += [(x0 + x, y) for y, row in enumerate(GLYPHS[ch]) for x, c in enumerate(row) if c == "X"]
        x0 += len(GLYPHS[ch][0]) + gap
    return out, x0 - gap


def path(px, size, ox, oy):
    """Every pixel a square in one path: shared edges leave no seams."""
    return "".join(f"M{ox + x * size:g} {oy + y * size:g}h{size:g}v{size:g}h{-size:g}z" for x, y in px)


def gradient(id_, x1, y1, x2, y2):
    return (f'<linearGradient id="{id_}" gradientUnits="userSpaceOnUse" x1="{x1:g}" y1="{y1:g}" x2="{x2:g}" y2="{y2:g}">'
            f'<stop offset="0" stop-color="{TEAL}"/><stop offset="1" stop-color="{BLUE}"/></linearGradient>')


def wordmark(size=10):
    px, w = pixels("hand")
    W, H = w * size, 8 * size
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">\n'
            f'  <!-- hand: the wordmark, from tools/logo.py -->\n'
            f'  <defs>{gradient("ink", 0, 0, W, 0)}</defs>\n'
            f'  <path fill="url(#ink)" d="{path(px, size, 0, 0)}"/>\n</svg>\n')


def icon():
    # a 52-unit tile in the margins macOS icons sit in (824 of 1024 px);
    # the h and an underscore cursor share a 3.4-unit pixel, 11 x 8 pixels
    m = 100 * 52 / 824
    p = 3.4
    ox, oy = (52 - 11 * p) / 2, (52 - 8 * p) / 2
    h, _ = pixels("h")
    cursor = [(x, 7) for x in range(7, 11)]
    glyph = (f'<path fill="url(#ink)" d="{path(h, p, ox, oy)}"/>'
             f'<path fill="{BLUE}" d="{path(cursor, p, ox, oy)}"/>')
    scan = "".join(f'<rect y="{i * 1.2:g}" width="52" height=".45"/>' for i in range(44))
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="{-m:.4f} {-m:.4f} {52 + 2 * m:.4f} {52 + 2 * m:.4f}">\n'
            f'  <!-- hand: the app icon, from tools/logo.py -->\n'
            f'  <defs>\n'
            f'    {gradient("ink", 10, 10, 42, 42)}\n'
            f'    <filter id="shadow" x="-20%" y="-20%" width="140%" height="140%"><feDropShadow dy="0.78" stdDeviation="1" flood-opacity="0.4"/></filter>\n'
            f'    <filter id="glow" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="1.6"/></filter>\n'
            f'    <clipPath id="tile"><rect width="52" height="52" rx="11.5"/></clipPath>\n'
            f'  </defs>\n'
            f'  <rect width="52" height="52" rx="11.5" fill="{TILE}" filter="url(#shadow)"/>\n'
            f'  <g filter="url(#glow)" opacity="0.5">{glyph}</g>\n'
            f'  {glyph}\n'
            f'  <g clip-path="url(#tile)" fill="#000" fill-opacity="0.1">{scan}</g>\n'
            f'  <rect x="0.35" y="0.35" width="51.3" height="51.3" rx="11.2" fill="none" stroke="#fff" stroke-opacity="0.1" stroke-width="0.7"/>\n'
            f'</svg>\n')


root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "res")
for name, svg in (("hand.svg", icon()), ("wordmark.svg", wordmark())):
    with open(os.path.join(root, name), "w") as f:
        f.write(svg)
    print("wrote res/" + name)

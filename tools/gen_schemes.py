#!/usr/bin/env python3
"""Generate hand's colour-scheme presets from mbadolato/iTerm2-Color-Schemes.

    git clone --depth 1 --filter=blob:none --sparse \\
        https://github.com/mbadolato/iTerm2-Color-Schemes /tmp/itc
    (cd /tmp/itc && git sparse-checkout set ghostty)
    tools/gen_schemes.py /tmp/itc/ghostty > include/hand/config/schemes_gen.hpp

The upstream commit hash and date are read from the checkout (git) and written
into the header; pass `--commit HASH --date DATE` when the source directory is
not a git checkout. The output depends only on the input files: no timestamps,
no locale, no filesystem order.

The same source maya compiles its schemes from, but hand keeps the WHOLE
palette -- a terminal needs all sixteen slots, not a semantic projection of
them. Each preset is: name, background, foreground, cursor, selection, the
sixteen ANSI colours, and the accent hand derives (the most chromatic of the
palette's blues/magentas/cyans that reads on the background), so the chrome
of every preset is coloured BY the preset. Appended after the palette: the
cursor's text colour and the selection's foreground, or kUnset when the theme
leaves them to the terminal.

Upstream colours are kept as they are, with one exception: a selection
background that is invisible (on the paper, or under the text drawn on it:
the theme's selection foreground, else the ink) is replaced by 30% of the
accent over the paper -- and then the theme's selection foreground, chosen
for the other background, is dropped (kUnset). And on a dark scheme whose
black is a light grey (a second text colour in some schemes), black is moved
to just off the paper (dark_black): it is what full-screen programs paint
backgrounds with, and a grey black made every one of them a grey slab. Its
twin, bright black, is the surface tone TUIs paint meters, selected rows and
headers with: above 3.2:1 on a dark paper it is brought to 2.2:1
(quiet_bright_black).

Schemes whose ink/paper contrast is below MIN_INK_CONTRAST are unreadable and
left out; the header lists them. A validation report (WCAG contrast, cursor
visibility, palette slots lost in the paper, duplicate names, light/dark
disagreements) goes to stderr and never fails the run.

Emitted sorted by name (case-folded) so lookup by name is a binary search.
"""

import colorsys
import re
import subprocess
import sys
from pathlib import Path

UNSET = 0xFF000000          # kUnset: "the theme doesn't set it"
MIN_INK_CONTRAST = 2.0      # below: excluded as unreadable
LIGHT_LUM = 0.35            # light := relative luminance(paper) > this

USAGE = "usage: gen_schemes.py [--commit HASH --date DATE] <iTerm2-Color-Schemes>/ghostty > include/hand/config/schemes_gen.hpp"


def hexval(s: str) -> int:
    s = s.strip().lstrip("#")
    if len(s) == 3:
        s = "".join(ch * 2 for ch in s)
    return int(s[:6], 16)


def parse(text: str) -> dict:
    p = {"palette": [None] * 16}
    for line in text.splitlines():
        m = re.match(r"\s*palette\s*=\s*(\d+)\s*=\s*(#?[0-9a-fA-F]{3,8})", line)
        if m:
            i = int(m.group(1))
            if 0 <= i < 16:
                p["palette"][i] = hexval(m.group(2))
            continue
        m = re.match(r"\s*([a-z-]+)\s*=\s*(#?[0-9a-fA-F]{3,8})\s*$", line)
        if m:
            p[m.group(1)] = hexval(m.group(2))
    return p


def rgb(c: int):
    return ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0


def lum(c: int) -> float:
    def ch(v):
        return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
    r, g, b = rgb(c)
    return 0.2126 * ch(r) + 0.7152 * ch(g) + 0.0722 * ch(b)


def contrast(a: int, b: int) -> float:
    la, lb = lum(a), lum(b)
    hi, lo = max(la, lb), min(la, lb)
    return (hi + 0.05) / (lo + 0.05)


def chroma(c: int) -> float:
    r, g, b = rgb(c)
    return colorsys.rgb_to_hsv(r, g, b)[1] * max(r, g, b)


def accent_of(p: dict) -> int:
    bg = p["background"]
    pal = p["palette"]
    candidates = [pal[i] for i in (12, 4, 13, 5, 14, 6, 10, 2) if pal[i] is not None]
    cur = p.get("cursor-color")
    if cur is not None and chroma(cur) > 0.25:
        candidates.insert(0, cur)
    readable = [c for c in candidates if contrast(c, bg) >= 3.0]
    pool = readable or candidates or [p["foreground"]]
    return max(pool, key=chroma) if readable else pool[0]


def upstream_rev(src: Path):
    try:
        out = subprocess.run(["git", "-C", str(src), "log", "-1", "--format=%H %cI"],
                             capture_output=True, text=True, check=True).stdout.split()
        return out[0], out[1]
    except Exception:
        return "unknown", "unknown"


def name_polarity(name: str):
    """'light' / 'dark' when the scheme's name says so, else None."""
    words = set(re.findall(r"[a-z]+", name.casefold()))
    light = words & {"light", "day", "dawn", "latte", "paper", "white", "morning", "lighter"}
    dark = words & {"dark", "night", "darker", "midnight", "black", "mocha", "moon", "storm"}
    if light and not dark:
        return "light"
    if dark and not light:
        return "dark"
    return None


def validate(rows, excluded) -> list:
    """The report: lines for stderr. Never fails."""
    r = []
    w = r.append

    def section(title, items, fmt, worst_first=None, limit=25):
        if worst_first:
            items = sorted(items, key=worst_first)
        w(f"== {title}: {len(items)}")
        for it in items[:limit]:
            w("   " + fmt(it))
        if len(items) > limit:
            w(f"   ... and {len(items) - limit} more")

    section(f"excluded, ink/paper contrast < {MIN_INK_CONTRAST}", excluded,
            lambda e: f"{e[0]!r}: {e[1]}")

    lowfg = [(row["name"], contrast(row["fg"], row["bg"]), row["fg"], row["bg"]) for row in rows
             if contrast(row["fg"], row["bg"]) < 3.0]
    section("ink/paper contrast < 3", lowfg,
            lambda e: f"{e[0]!r}: {e[1]:.2f}  (ink #{e[2]:06X} on #{e[3]:06X})", lambda e: e[1])

    lowcur = [(row["name"], contrast(row["cur"], row["bg"]), row["cur"], row["bg"]) for row in rows
              if contrast(row["cur"], row["bg"]) < 1.5]
    section("cursor/paper contrast < 1.5", lowcur,
            lambda e: f"{e[0]!r}: {e[1]:.2f}  (cursor #{e[2]:06X} on #{e[3]:06X})", lambda e: e[1])

    eq = [(row["name"], [i for i, c in enumerate(row["pal"]) if c == row["bg"]]) for row in rows]
    eq = [e for e in eq if e[1]]
    nonzero = [e for e in eq if e[1] != [0]]
    w(f"   ({len(eq) - len(nonzero)} of these only have slot 0 == paper, which is the usual convention)")
    section("ansi slot == paper", eq, lambda e: f"{e[0]!r}: slots {e[1]}",
            lambda e: (-len([i for i in e[1] if i != 0]), e[0].casefold()))

    seen, dups = {}, []
    for row in rows:
        k = row["name"].casefold()
        if k in seen:
            dups.append((seen[k], row["name"]))
        seen[k] = row["name"]
    section("duplicate names (case-insensitive)", dups, lambda e: f"{e[0]!r} / {e[1]!r}")

    pol = []
    for row in rows:
        lb, lf = lum(row["bg"]), lum(row["fg"])
        why = []
        if row["light"] and lf > lb:
            why.append("flag light but ink brighter than paper")
        if not row["light"] and lf < lb:
            why.append("flag dark but ink darker than paper")
        np = name_polarity(row["name"])
        if np and (np == "light") != row["light"]:
            why.append(f"name says {np}")
        if why:
            pol.append((row["name"], lb, lf, why))
    section(f"light-flag disagreements (light := L(paper) > {LIGHT_LUM})", pol,
            lambda e: f"{e[0]!r}: L(paper)={e[1]:.3f} L(ink)={e[2]:.3f}: {'; '.join(e[3])}", limit=60)

    selfg = [(row["name"], contrast(row["sfg"], row["sel"])) for row in rows
             if row["sfg"] != UNSET and contrast(row["sfg"], row["sel"]) < 3.0]
    section("selection fg/bg contrast < 3 (upstream selection kept)", selfg,
            lambda e: f"{e[0]!r}: {e[1]:.2f}", lambda e: e[1])

    derived = [row["name"] for row in rows if row["derived_sel"]]
    section("selection background derived (invisible upstream)", derived, lambda e: repr(e), limit=10)
    return r


def derive_selection(p, bg):
    """30% of the accent over the paper."""
    a = accent_of(p)
    sel = 0
    for sh in (16, 8, 0):
        x = (bg >> sh) & 255
        y = (a >> sh) & 255
        sel |= int(x + (y - x) * 0.3) << sh
    return sel


def toward(c, bg, target, start=1):
    """c moved toward the paper (its tint kept) until it is `target`:1 on it."""
    for i in range(start, 100):
        t = i / 100
        out = 0
        for sh in (16, 8, 0):
            x = (bg >> sh) & 255
            y = (c >> sh) & 255
            out |= int(round(x + (y - x) * t)) << sh
        if contrast(out, bg) >= target:
            return out
    return c


def quiet_bright_black(pal, bg, fg):
    """Bright black is the surface tone of a dark scheme as much as a text
    colour: TUIs (btop, fzf, lazygit, rockbottom) paint meter grooves,
    selected rows and headers with it. Well-made dark schemes keep it about
    2-3:1 on the paper (Catppuccin 2.5, Dracula 3.0, Nord 2.1); some set it
    to a second white (Aztec Sunset 9.4:1), and every one of those surfaces
    came out a light grey slab (4.2:1 still reads as one). Above 3.2:1 (past
    Dracula's 3.0) it is brought to 2.2:1, Nord's and GitHub Dark's --
    readable as dim text, quiet as a surface -- its tint kept."""
    if lum(bg) >= lum(fg) or contrast(pal[8], bg) <= 3.2:
        return pal
    return list(pal[:8]) + [toward(pal[8], bg, 2.2)] + list(pal[9:])


def dark_black(pal, bg, fg):
    """Black is what full-screen programs paint behind things (cmatrix's rain,
    a meter's empty track, a selected row): on a dark scheme it is a step off
    the paper. Some schemes set it to a light grey (as a second text colour);
    there every black background came out a grey slab. Such a black is moved
    toward the paper, keeping its tint, until it sits just off it."""
    if lum(bg) >= lum(fg) or contrast(pal[0], bg) <= 3.0:
        return pal
    c0 = pal[0]
    for i in range(1, 100):
        t = i / 100
        out = 0
        for sh in (16, 8, 0):
            x = (bg >> sh) & 255
            y = (c0 >> sh) & 255
            out |= int(round(x + (y - x) * t)) << sh
        if contrast(out, bg) >= 1.3:
            return [out] + list(pal[1:])
    return pal


def main() -> int:
    args = sys.argv[1:]
    commit = date = None
    while args and args[0].startswith("--"):
        if args[0] == "--commit" and len(args) > 1:
            commit, args = args[1], args[2:]
        elif args[0] == "--date" and len(args) > 1:
            date, args = args[1], args[2:]
        else:
            print(USAGE, file=sys.stderr)
            return 2
    if len(args) != 1:
        print(USAGE, file=sys.stderr)
        return 2
    src = Path(args[0])
    if commit is None or date is None:
        gc, gd = upstream_rev(src)
        commit, date = commit or gc, date or gd

    rows, excluded = [], []
    files = sorted((f for f in src.iterdir() if f.is_file()), key=lambda x: (x.name.casefold(), x.name))
    for f in files:
        p = parse(f.read_text(encoding="utf-8", errors="replace"))
        if "background" not in p or "foreground" not in p or any(v is None for v in p["palette"]):
            excluded.append((f.name, "incomplete (no background/foreground or a missing palette slot)"))
            continue
        name = f.name
        bg, fg = p["background"], p["foreground"]
        if contrast(fg, bg) < MIN_INK_CONTRAST:
            excluded.append((name, f"ink #{fg:06X} on paper #{bg:06X}: contrast {contrast(fg, bg):.2f}"))
            continue
        cursor = p.get("cursor-color", fg)
        cursor_text = p.get("cursor-text", UNSET)
        sel = p.get("selection-background", None)
        sel_fg = p.get("selection-foreground", UNSET)
        derived = False
        # the selection is read with the theme's own selection text when it has one
        # (a light selection under dark text on a dark scheme is a choice, not a bug)
        sel_text = fg if sel_fg == UNSET else sel_fg
        if sel is None or contrast(sel, bg) < 1.05 or contrast(sel, sel_text) < 2.5:
            sel = derive_selection(p, bg)   # 30% of the accent over the paper
            sel_fg = UNSET       # chosen for a background we threw away
            derived = True
        pal = quiet_bright_black(dark_black(p["palette"], bg, fg), bg, fg)
        # what an older hand shipped for this scheme, where it differs: a theme
        # copied from it then still holds that colour, and hand moves it on
        # (config: migrate_theme) -- the slot numbers are hand::theme::Slot's
        stale = []
        if pal[0] != p["palette"][0]:
            stale.append((0, p["palette"][0]))           # the upstream grey black
        if pal[8] != p["palette"][8]:
            stale.append((8, p["palette"][8]))           # the upstream light bright black
        old_rule = p.get("selection-background", None)
        if not derived and (old_rule is None or contrast(old_rule, bg) < 1.05 or contrast(old_rule, fg) < 2.5):
            stale.append((20, derive_selection(p, bg)))  # the selection the old rule derived
        rows.append(dict(name=name, light=lum(bg) > LIGHT_LUM, bg=bg, fg=fg, cur=cursor, sel=sel,
                         pal=pal, acc=accent_of(p), ct=cursor_text, sfg=sel_fg,
                         derived_sel=derived, stale=stale))

    def col(c: int) -> str:
        return "kUnset" if c == UNSET else f"0x{c:06X}"

    out = []
    w = out.append
    w("#pragma once")
    w("// hand: colour-scheme presets.")
    w("//")
    w("// GENERATED by tools/gen_schemes.py from mbadolato/iTerm2-Color-Schemes")
    w("// (ghostty format). Do not edit by hand; re-run the generator:")
    w("//")
    w("//   git clone --depth 1 --filter=blob:none --sparse \\")
    w("//       https://github.com/mbadolato/iTerm2-Color-Schemes /tmp/itc")
    w("//   (cd /tmp/itc && git sparse-checkout set ghostty)")
    w("//   tools/gen_schemes.py /tmp/itc/ghostty > include/hand/config/schemes_gen.hpp")
    w("//")
    w(f"// Upstream commit: {commit}")
    w(f"// Upstream date:   {date}")
    w("//")
    w(f"// {len(rows)} presets, sorted by case-folded name.")
    if excluded:
        w("//")
        w(f"// Excluded ({len(excluded)}):")
        for n, why in excluded:
            w(f"//   {n}: {why}")
    w("")
    w("#include <array>")
    w("#include <cstdint>")
    w("#include <string_view>")
    w("")
    w("namespace hand::presets {")
    w("")
    w("/// A colour the theme doesn't set (cursor_text, selection_fg): the terminal decides.")
    w(f"inline constexpr std::uint32_t kUnset = 0x{UNSET:08X}u;")
    w("")
    w("struct Preset {")
    w("    std::string_view name;")
    w("    bool             light;")
    w("    std::uint32_t    paper, ink, cursor, selection, accent;")
    w("    std::array<std::uint32_t, 16> ansi;")
    w("    std::uint32_t    cursor_text;    ///< text under the block cursor, or kUnset")
    w("    std::uint32_t    selection_fg;   ///< text in the selection, or kUnset")
    w("};")
    w("")
    w(f"inline constexpr std::array<Preset, {len(rows)}> all{{{{")
    for r in rows:
        esc = r["name"].replace("\\", "\\\\").replace('"', '\\"')
        ansi = ", ".join(f"0x{c:06X}" for c in r["pal"])
        w(f'    {{"{esc}", {"true" if r["light"] else "false"}, 0x{r["bg"]:06X}, 0x{r["fg"]:06X}, '
          f'0x{r["cur"]:06X}, 0x{r["sel"]:06X}, 0x{r["acc"]:06X},')
        w(f"     {{{ansi}}},")
        w(f"     {col(r['ct'])}, {col(r['sfg'])}}},")
    w("}};")
    w("")
    stale = [(i, slot, v) for i, r in enumerate(rows) for slot, v in r["stale"]]
    w("/// A colour an older hand shipped for a preset (hand::theme::Slot `slot`:")
    w("/// 0 black, 8 bright black, 20 selection), now corrected: a theme copied from the preset")
    w("/// then and still holding it takes the preset's colour now.")
    w("struct Stale { std::uint16_t preset; std::uint8_t slot; std::uint32_t was; };")
    w(f"inline constexpr std::array<Stale, {len(stale)}> stale{{{{")
    for i, slot, v in stale:
        w(f"    {{{i}, {slot}, 0x{v:06X}}},")
    w("}};")
    w("")
    w("}  // namespace hand::presets")
    sys.stdout.buffer.write(("\n".join(out) + "\n").encode("utf-8"))

    for line in validate(rows, excluded):
        print(line, file=sys.stderr)
    print(f"{len(rows)} presets, {len(excluded)} excluded (upstream {commit} {date})", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())

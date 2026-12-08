#!/usr/bin/env python3
"""Synthetic terminal byte streams with the shapes zero and an agent TUI
(agentty, Claude Code) produce, for `hand --replay` gates in ctest. No real
capture is checked in (those hold user names, paths, prompts); these are
built from what the captures showed:

  zero      a DECSTBM region over the program's rows, its bar on the row
            below, repainted with ~11-parameter truecolor SGR per cell inside
            DEC 2026 frames; the program's own frames ending \\e[J\\e[?2026l
  agent     an inline live region (input box, status line with braille
            spinner and block-element sparklines) redrawn in place every
            frame, committing finished lines above it into scrollback
  flood     thousands of colour lines with box drawing, fast

    gen_streams.py OUT_DIR
"""
import os, random, sys

random.seed(7)
COLS, ROWS = 100, 30
ESC = "\x1b"

def sgr_rgb(fg, bg, bold=False):
    return f"{ESC}[0;{'1;' if bold else ''}38;2;{fg[0]};{fg[1]};{fg[2]};48;2;{bg[0]};{bg[1]};{bg[2]}m"

def bar(row, i):
    """zero's bar: a gradient chip, tabs, a clock -- one SGR per cell."""
    s = f"{ESC}[?25l{ESC}(B\x0f{ESC}[0m{ESC}[{row};1H"
    chip = " \u26a1 work \u25be "
    for k, ch in enumerate(chip):
        s += sgr_rgb((19, 21, 25), (238, 93 - 2 * k, 67 + 2 * k), True) + ch
    for t in range(3):
        s += sgr_rgb((255, 202, 40), (83, 74, 45)) + f" {t + 1} " + sgr_rgb((255, 202, 40), (83, 74, 45), True) + f"tab{t}" + " "
    s += sgr_rgb((143, 212, 109), (28, 30, 37), True) + " \uff0b "
    s += sgr_rgb((207, 166, 41), (28, 30, 37)) + " " * 40
    s += sgr_rgb((134, 112, 43), (28, 30, 37)) + f" 10:{i % 60:02d} {ESC}[0m"
    return s

def zero_frame(body, row, i):
    """zero relays the program's bytes and paints its bar after, in one frame."""
    return f"{ESC}[?2026h" + body + bar(row, i) + f"{ESC}[{row - 1};1H{ESC}[?25h{ESC}[?2026l"

SPIN = "\u280b\u2819\u2839\u2838\u283c\u2834\u2826\u2827\u2807\u280f"
SPARK = "\u2581\u2582\u2583\u2584\u2585\u2586\u2587\u2588"

def agent_live(i, h):
    """an agent's live region, h rows: box, status with spinner + sparkline."""
    rows = [
        "\u250c" + "\u2500" * (COLS - 4) + "\u2510",
        "\u2502 \u203a " + ("x" * (i % 70)).ljust(COLS - 7) + "\u2502",
        "\u2502    Model  \u2726 high".ljust(COLS - 3) + "\u2502",
        "\u2514" + "\u2500" * (COLS - 4) + "\u2518",
        f"\u2502 \u258c {SPIN[i % 10]} Streaming {i / 10:5.1f}s  " + "".join(SPARK[(i + k) % 8] for k in range(18))
        + f" \u00b7 CTX {i % 100:3d}% " + "\u2591" * 10 + "\u2502",
    ]
    rows = rows[:h]
    s = f"{ESC}[?2026h{ESC}[?25l{ESC}[{h}A\r"
    for r in rows:
        s += f"{ESC}[2K{ESC}[38;5;{100 + i % 100}m{r}{ESC}[0m\r\n"
    return s + f"{ESC}[J{ESC}[?2026l"

def stream_agent_in_zero():
    out = f"{ESC}[1;{ROWS - 1}r{ESC}[{ROWS - 1};1H" + bar(ROWS, 0)
    out += "\r\n" * 6
    for i in range(1500):
        body = ""
        if i % 3 == 0:      # a finished line commits above the live region
            body += f"{ESC}[?2026h{ESC}[6A\r{ESC}[2K  \u25b8 committed line {i}: " + "lorem ipsum " * (i % 6) + f"\r\n\r\n\r\n\r\n\r\n\r\n{ESC}[?2026l"
        body += agent_live(i, 5)
        out += zero_frame(body, ROWS, i)       # \e[J took the bar: zero repaints it, in the same frame
    return out

def stream_flood_in_zero():
    out = f"{ESC}[1;{ROWS - 1}r{ESC}[{ROWS - 1};1H" + bar(ROWS, 0) + f"{ESC}[{ROWS - 1};1H"
    for i in range(20000):
        out += f"{ESC}[3{1 + i % 7}m\u2502 {i:6d} \u2502{ESC}[0m " + "=" * (i % 70) + "\r\n"
        if i % 200 == 0: out += zero_frame("", ROWS, i)
    return out

def stream_wide():
    """CJK, emoji, combining marks: wide-cell paths."""
    out = ""
    for i in range(3000):
        out += f"{i:5d} \u4e2d\u6587\u5b57 \U0001f680 e\u0301 \u00e0 " + "\u2588" * (i % 30) + "\r\n"
    return out

d = sys.argv[1] if len(sys.argv) > 1 else "."
os.makedirs(d, exist_ok=True)
for name, s in (("agent-in-zero", stream_agent_in_zero()), ("flood-in-zero", stream_flood_in_zero()), ("wide", stream_wide())):
    open(os.path.join(d, name + ".bin"), "wb").write(s.encode("utf-8"))

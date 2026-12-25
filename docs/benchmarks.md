# How fast is hand?

Measured, against every other terminal we could install, on the standard
throughput suite: [vtebench](https://github.com/alacritty/vtebench) (the one
alacritty, foot and others publish). Each number is the median time, in
milliseconds, that the terminal took to take one ~1 MiB sample of that
workload off the pty. **Lower is faster**, and the fastest in each row is bold.

| benchmark (ms) | **hand** | alacritty | kitty | ghostty | wezterm | foot | rio | konsole | xterm | st | contour |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| cursor_motion | **4** | 9 | 12 | 6 | 38 | 7 | 8 | 35 | 831 | 22 | 28 |
| dense_cells | **14** | 29 | 34 | 28 | 151 | 24 | 22 | 98 | 1302 | 227 | 38 |
| light_cells | **1** | 6 | 3 | **1** | 49 | 3 | 3 | 40 | 36 | 10 | 53 |
| medium_cells | **4** | 7 | 8 | 6 | 48 | 6 | 5 | 130 | 372 | 15 | 35 |
| scrolling | **25** | 116 | 160 | 120 | 157 | 88 | 121 | 147 | 337 | 148 | 232 |
| scrolling_bottom_region | **22** | 116 | 148 | 132 | 165 | 96 | 130 | 156 | 155 | 149 | 170 |
| scrolling_bottom_small_region | **22** | 122 | 157 | 134 | 168 | 104 | 130 | 159 | 157 | 155 | 329 |
| scrolling_fullscreen | 7 | 7 | 13 | 22 | 32 | **4** | **4** | 24 | 25 | 11 | 9 |
| scrolling_top_region | **22** | 124 | 143 | 135 | 171 | 104 | 114 | 159 | 159 | 149 | 338 |
| scrolling_top_small_region | **23** | 123 | 150 | 136 | 166 | 114 | 124 | 165 | 161 | 155 | 337 |
| sync_medium_cells | **4** | 8 | 22 | 5 | 64 | 8 | 5 | 962 | 370 | 18 | 35 |
| unicode | **1** | 6 | 6 | **1** | 509 | 11 | 8 | 26 | 291 | 9 | 28 |
| **× the fastest, geometric mean** | **1.05** | 3.56 | 4.46 | 2.76 | 14.38 | 2.99 | 3.01 | 13.78 | 29.13 | 6.41 | 10.13 |

**hand is the fastest at eleven of the twelve workloads**, and by far the
best overall: across all twelve it is, on average, 1.05× the time of the
fastest terminal on each; the next best are ghostty (2.76×), foot (2.99×)
and rio (3.01×).

- **Output a line at a time** (the five `scrolling*` workloads, `y\n` as
  fast as the program can write it): **3.5–5× faster than foot**, the next
  best, and about 5× faster than alacritty, ghostty and rio.
- **Busy screens** (`dense_cells`, every cell its own colours): **twice as
  fast as anyone**. Cursor movement, partial updates and synchronized
  frames: fastest too.
- **Unicode** (46,607 different characters, most of them CJK and Hangul):
  tied with ghostty for first, 6× faster than the rest.

The one it is not first at is **`scrolling_fullscreen`** (7 ms, foot and rio
4). That workload writes 100,000 short lines before each sample (not
timed), then the sample: 6,600 full-width lines. hand gets through the whole
round about three times sooner than it used to (10 ms instead of 30), but
now the untimed lines arrive as fast as the timed ones, and hand is still
drawing them when the timed sample starts; before, the kernel slowed the
writer down during the untimed part and hand had caught up by then.

## How it was measured

```sh
tools/bench/vs.sh               # every terminal installed, ~25 minutes
tools/bench/vs.sh out hand foot # or just some of them
```

- **Same conditions for all.** Each terminal runs in its own isolated
  headless Wayland compositor (sway, GPU renderer; X11 ones through
  Xwayland), one window filling a 1600×1000 output, with the same font
  (DejaVu Sans Mono, 16 px) and everything else at its defaults. Each gets
  ~52×160 cells; the exact grid is recorded with the results.
- **vtebench runs inside the terminal**, ten seconds of samples per
  benchmark after a warm-up, and reports how long writing each sample
  blocked. The table is the median of those samples.
- **Machine:** Intel Core i5-12400F (6 cores, 12 threads), NVIDIA RTX 4060,
  Garuda Linux (Arch), kernel 7.3.6, December 2026. Terminal versions: alacritty 0.17.0,
  kitty 0.51.1, ghostty 1.4.0, wezterm 20260716, foot 1.28.0, rio 0.5.32,
  konsole 26.08.3, xterm 411, st 0.9.3, contour 0.7.0.

The numbers move with the machine: the other terminals' scrolling ones by up
to ±15% from run to run (they are mostly the kernel's scheduler), the rest by
a millisecond or two. Run it on yours.

On a Mac, `tools/bench/mac.py` measures what hand costs in a real window:
CPU, instructions, wakeups, memory and GPU power, idle, with one cell
changing 60 times a second, and scrolling. Give it two builds and it compares them, their runs
alternating:

```sh
tools/bench/mac.py build-rel/hand
tools/bench/mac.py old/hand build-rel/hand
```

## What made the difference

- **hand does the kernel's line-ending work itself during a flood** (Linux).
  Every pty starts with `ONLCR` on: the kernel turns each `\n` a program
  writes into `\r\n`, and it does so one line at a time, two driver writes
  and a wakeup per line. That, not the terminal, set the pace of every
  `scrolling*` workload in every terminal: the writing program spent ~100
  ms per megabyte inside the kernel, whoever was reading. Once a burst of
  output passes 64 KB, hand turns `ONLCR` off on the pty and reads each
  `\n` as the `\r\n` the kernel would have made of it (only while output
  processing is on: a raw-mode program's `\n` stays a bare line feed). It
  hands `ONLCR` back to the kernel as soon as the output pauses or hand
  stops reading to catch up, draining what the kernel holds first, so no
  line crosses a mode change untranslated. The same megabyte of `y\n` now
  leaves the writer in ~1.3 ms instead of ~120. `scrolling`: 132 ms → 25.
  (`HAND_KERNEL_ONLCR=1` leaves it to the kernel.)
  Not on macOS: there, changing the mode from the terminal's end of the pty
  throws away the output the kernel still holds, so lines would be lost, and
  its line endings cost far less to begin with.
- **A glass window's frames cost half the GPU power or less on macOS.** Most of
  what a see-through window costs is not in the terminal's process: the
  window server put it together again, all of it, on every frame, a
  spinner's one cell as much as a new screen. Two things made that dear. It
  works the window's shadow out from its pixels each time, so hand draws the
  same shadow once, into a still window underneath (`MAYAG_SHADOW=system`
  for the system's); and the usual call for blurring what is behind blurs
  everything again, so the blur is a backdrop layer now
  (`MAYAG_BLUR=window` for that call). The whole GPU's power on an M1, a
  960×600 pt window at opacity 0.9 and blur 28, nothing else moving:

  | | 0.5.1 | now |
  |---|---|---|
  | one cell changing 60 times a second | 717 mW | 265 mW |
  | scrolling, 60 lines a second | 1275 mW | 662 mW |

  A frame is on the glass sooner too, 6.4 ms after it is handed over
  instead of 8.7 (median, scrolling).
- **A quiet tab sleeps.** Each tab's reader woke 20 times a second to see
  whether it should stop. A stop wakes it now, so a tab with nothing to say
  costs no wakeup at all, however many are open (not on Windows, where only
  asking tells that a shell has ended).
- **The minimap draws in bulk.** A screen of coloured words is thousands of
  bars, and each was pushed on its own, its colour converted with three
  `pow()`s. They are filled in one go, byte colours come from a table of the
  same values, and a new line re-reads the row it changed, not the screen.
  The self-test compares the map with one made from nothing, 6,000 random
  steps.
- **Scrolling hardly hashes tiles (macOS).** To redraw only what changed, every
  64-pixel tile was hashed on every frame, and a scroll changes them all: it
  was about a quarter of a scrolling frame's CPU. What differs between two
  frames' lists already bounds the change; hashing is tried now and then,
  and less often while it adds nothing.

  This, the minimap and the glass window's changes together halve what a
  frame costs the CPU. Instructions per frame, every thread, in the window
  above (`tools/bench/mac.py`, medians of 3):

  | | 0.5.1 | now |
  |---|---|---|
  | one cell changing 60 times a second | 6.7 M | 3.1 M |
  | scrolling, 60 lines a second | 15.2 M | 7.5 M |
- **A frame that changes one cell costs what one cell costs (Linux).** A
  blinking cursor, a spinner or a typed key changes a cell or two, and the
  frame around it was made again whole: every row's quads copied into the
  frame's list (40,000 of them, 5 MB, in a wide window), the list compared
  with the last one to see what to send the GPU, and each quad read once
  more to put the passes in order. Now a row that did not change is found
  lying where it was in the list's storage; two frames that replayed the
  same row at the same place are known to be the same there without a look;
  and a line of text or the minimap's strip of bars is placed as one thing,
  not glyph by glyph. A screen that moved keeps the rows it had (by their
  tokens, however far they moved: two lines of output between frames used
  to build every row again), and the minimap reads a line of history once,
  not each time the history grows. Instructions per frame, every thread, a
  3408×1366 window (423×83 cells) of coloured text, glass look
  (`tools/bench/frames.py`, medians of 3, in a headless sway on the GPU):

  | | before | now |
  |---|---|---|
  | the cursor fading | 21.1 M | 2.6 M |
  | one cell changing 60 times a second | 23.4 M | 3.0 M |
  | typing, a character a frame | 27.6 M | 10.0 M |
  | scrolling, 60 lines a second | 43.0 M | 25.0 M |

  In CPU time that is 6.7 → 1.6 ms a frame for the cursor and 6.4 → 3.4 for
  a key, on a machine busy with other work. The pixels are the same: the
  screen was photographed from both builds and compared.
- **The compositor is told what changed (Linux).** The GPU draws the whole
  frame, but the compositor keeps what it showed, and a frame that says
  "only these boxes changed" (`VK_KHR_incremental_present`) lets it repaint
  those and not the window, its shadow and the blur behind a see-through
  one. A typed key now damages its cell and the minimap's strip, a spinner
  an 11×17 px box; scrolling still damages all of it, as it must. The boxes
  come from the two frames' lists, and a test draws 400 random pairs of
  frames with the reference rasteriser to check that no pixel outside them
  differs. (`MAYAG_GPU_DAMAGE=0` damages the whole window, as before.)
- **A line of output moves the screen, and builds one row (Linux).** After
  the above, a scrolling frame still did most of its work for nothing. A
  row is kept by what it shows, but its place among its siblings was part
  of what it was compared by, and a line of output moves every row one
  place up: each was styled, laid out and painted again. A row that holds
  nothing the pointer can be over is now the same row wherever it sits. A
  build log at a line a frame slid one line in and snapped the next, by
  turns, and every sliding frame drew the screen at an offset nothing was
  kept for: a stream snaps, and only the first line after a rest glides.
  The minimap was rebuilt for every line, thousands of bars; while output
  streams it follows a tenth of a second behind, and is exact the moment the
  output stops. A typed character put one more glyph into the frame's list
  and moved everything after it, megabytes under a long minimap, to be
  copied and sent to the GPU again; a row's glyphs now come in blocks of
  sixteen, so fifteen keys of sixteen move nothing. A blinking cursor's
  fade ran on a timer of its own beside the output's frames (a spinner's 60
  frames a second were 78); it takes the same frames now. And putting the
  passes in order looked into every one of the ninety tiles a line of text
  crosses: a wide box is kept by its band of tiles, once (37 → 2 µs for a
  screen of text).

  A 1600×1000 window of coloured text with a few hundred
  lines of history, the stock look, 60 changes a second, medians of 3 on a
  machine busy with other work (`tools/bench/frames.py`). Instructions are
  hand's own, millions a second; the CPU time is every thread of each
  terminal, the GPU driver's and the kernel's share included:

  | | instructions, M a second | | CPU, ms a second | | | | |
  |---|---:|---:|---:|---:|---:|---:|---:|
  | | before | now | before | now | alacritty | kitty | foot |
  | one cell changing (a spinner) | 113 | 63 | 36 | 34 | 34 | 27 | 19 |
  | typing, a character a frame | 173 | 90 | 50 | 43 | 33 | 35 | 19 |
  | scrolling, 60 lines a second | 518 | 150 | 87 | 62 | 33 | 28 | 36 |

  hand runs fewer instructions than alacritty does (210 M a second in all
  three) and still takes longer over a scrolling frame: what is left is
  memory, not work. Every glyph on the screen is 128 bytes in the frame's list with its
  place in the window written into it, so a screen that moves is written
  again and sent to the GPU again, 700 kB a line here. That is the next
  thing to go.
- **A screen that moves is the rows it was, somewhere else (Linux).** That
  went. A row that was drawn before stays in the GPU's memory as it was
  drawn, and is drawn again with one offset for all of it: the sum that
  moved each glyph on the CPU is made by the vertex shader, on the same
  numbers, so the pixels are the same to the bit (260 frames of rows moved,
  clipped, typed over and drawn anew are checked against the old way on
  the GPU itself). A line of output sends that line, a hundred-odd glyphs,
  where it sent the screen; a glide sends nothing. Around every row stood
  a box whose only job was to say where the row goes, and it was built,
  styled, laid out, painted and torn down for every row of every frame: a
  row that had not changed cost thirteen thousand instructions a frame,
  most of them the box. A row is placed itself now. A frame that puts the
  same things in the same places as the last is not put in order again.
  The thread that reads the shell was woken after every chunk to be told
  the window had taken it, with nothing to send next: sixty wakes a
  second under a spinner. And the minimap follows a stream a quarter of a
  second behind, its thousands of bars written once in the few colours a
  palette comes to. A new row was painted and sent twice, the frame it
  appeared and again the frame after, to be kept: it is kept as it is first
  painted.

  The same window and loads as above, on a machine far busier than it was
  for that table (forty jobs on twelve cores: read a row across, not
  against the table above). "Before" is hand as that table left it:

  | | instructions, M a second | | CPU, ms a second | | | | |
  |---|---:|---:|---:|---:|---:|---:|---:|
  | | before | now | before | now | alacritty | kitty | foot |
  | one cell changing (a spinner) | 58 | 38 | 95 | 79 | 81 | 73 | 30 |
  | typing, a character a frame | 85 | 42 | 97 | 63 | 70 | 65 | 27 |
  | scrolling, 60 lines a second | 143 | 56 | 135 | 81 | 75 | 72 | 53 |

  That is about what kitty costs (39, 48 and 49 M instructions a second)
  and between a sixth and a quarter of alacritty's instructions (201, 268,
  210); foot,
  which draws without the GPU, uses the least CPU at all three. The CPU
  columns move by ten or twenty per cent from run to run on a machine this
  busy. hand still wakes twice as often as kitty (about 400 times a second
  against 200): the difference is the Vulkan driver's own two threads.
- **Non-ASCII text parses 3× faster.** Runs of three-byte UTF-8 (CJK,
  Hangul, kana, box drawing) are decoded four characters at a time with
  SIMD; CJK ideographs and Hangul syllables skip the width and grapheme
  tables, which they never need; a wide character's two cells are written
  as three 16-byte stores. 240 → 730 MB/s in the model
  (`tools/bench/feed_bench.cpp`). `unicode`: 5 ms → 1.
- **A terminal row is one canvas, not a node per run of text.** A screen
  where every cell has its own colours (`dense_cells`) built ~8,000 styled
  text nodes a frame; now each row draws its runs from one canvas, exactly as
  the nodes would have. 324 ms → 14 ms.
- **Floods space their frames.** When output arrives faster than hand can
  draw, frames are spaced so drawing takes at most a quarter of the time,
  and a frame rasterises at most 4 ms of never-seen glyphs (the rest appear
  in the next frames). A screen of new CJK glyphs took 100–230 ms to draw in
  one go, and everything waited behind it. Typing during a flood still draws
  at once, and the final screen is the same, pixel for pixel.
- **Scroll regions move no cells.** A scroll inside a region (a status bar,
  vim, tmux) rotates the rows' positions instead of copying them: four times
  faster in the model.

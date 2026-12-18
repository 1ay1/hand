# How fast is hand?

Measured, against every other terminal we could install, on the standard
throughput suite: [vtebench](https://github.com/alacritty/vtebench) (the one
alacritty, foot and others publish). Each number is the median time, in
milliseconds, that the terminal took to take one ~1 MiB sample of that
workload off the pty. **Lower is faster**, and the fastest in each row is bold.

| benchmark (ms) | **hand** | alacritty | kitty | ghostty | wezterm | foot | rio | konsole | xterm | st | contour |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| cursor_motion | **5** | 9 | 12 | 7 | 36 | 8 | 8 | 35 | 831 | 22 | 28 |
| dense_cells | **14** | 29 | 34 | 29 | 148 | 26 | 22 | 98 | 1243 | 228 | 42 |
| light_cells | **1** | 6 | 3 | **1** | 47 | 3 | 2 | 39 | 36 | 10 | 53 |
| medium_cells | **3** | 7 | 8 | 6 | 47 | 6 | 5 | 122 | 370 | 15 | 33 |
| scrolling | 132 | 112 | 161 | 121 | 150 | **96** | 112 | 146 | 338 | 146 | 241 |
| scrolling_bottom_region | 133 | 114 | 134 | 134 | 165 | **98** | 133 | 155 | 151 | 147 | 172 |
| scrolling_bottom_small_region | 124 | 120 | 137 | 135 | 170 | **102** | 121 | 156 | 154 | 158 | 338 |
| scrolling_fullscreen | **4** | 7 | 8 | 19 | 32 | **4** | **4** | 33 | 25 | 12 | 9 |
| scrolling_top_region | 134 | 120 | 148 | 131 | 165 | **104** | 117 | 159 | 159 | 154 | 334 |
| scrolling_top_small_region | 129 | 116 | 146 | 130 | 164 | **95** | 122 | 158 | 156 | 151 | 340 |
| sync_medium_cells | **4** | 8 | 22 | 6 | 66 | 7 | 5 | 955 | 373 | 18 | 34 |
| unicode | 5 | 6 | 6 | **1** | 529 | 11 | 8 | 25 | 297 | 8 | 27 |
| **× the fastest, geometric mean** | **1.28** | 1.92 | 2.28 | 1.53 | 7.75 | 1.63 | 1.57 | 7.58 | 15.76 | 3.49 | 5.55 |

**hand has the best score overall**: across all twelve workloads it is, on
average, 1.28× the time of the fastest terminal on each, and the next best
are ghostty (1.53×), rio (1.57×) and foot (1.63×). It is fastest at every
workload that is about the terminal drawing a busy screen: full-screen
colour (`dense_cells`, twice as fast as anyone), cursor movement, partial
updates, synchronized frames.

Where it is not first:

- **The five `scrolling*` workloads** (a line at a time, `y\n`, as fast as
  the program can write it). Every terminal lands within ~35% here, because
  the cost is mostly the Linux kernel's own pty path: the writing program
  was 100% busy in the kernel under every terminal we measured. foot gets
  the most out of it (~96 ms against hand's ~130). We traced why: the
  writing program runs ~18% more instructions per cycle under foot, which
  reads the pty less often and so contends less with the writer inside the
  kernel. We tried a dozen ways of reading differently; none beat hand's
  current reader on this machine, and the gap is the next thing to close.
- **`unicode`** (46,607 different characters, most of them CJK): ghostty 1 ms,
  hand 5 ms. Here hand is limited by parsing on its UI thread; ghostty parses
  on a thread of its own.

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

The numbers move with the machine: the scrolling ones by up to ±15% from run
to run (they are mostly the kernel's scheduler), the others by a millisecond
or two. Run it on yours.

## What made the difference

- **A terminal row is one canvas, not a node per run of text.** A screen
  where every cell has its own colours (`dense_cells`) built ~8,000 styled
  text nodes a frame; now each row draws its runs from one canvas, exactly as
  the nodes would have. 324 ms → 14 ms.
- **Floods space their frames.** When output arrives faster than hand can
  draw, frames are spaced so drawing takes at most a quarter of the time,
  and a frame rasterises at most 4 ms of never-seen glyphs (the rest appear
  in the next frames). A screen of new CJK glyphs took 100–230 ms to draw in
  one go, and everything waited behind it. `unicode`: 386 ms → 5 ms. Typing
  during a flood still draws at once, and the final screen is the same,
  pixel for pixel.
- **Scroll regions move no cells.** A scroll inside a region (a status bar,
  vim, tmux) rotates the rows' positions instead of copying them: four times
  faster in the model (`tools/bench/feed_bench.cpp`), though the end-to-end
  benchmarks above are bound by the kernel.

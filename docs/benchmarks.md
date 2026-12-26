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
- **A screen that moves is the rows it was, somewhere else (Linux).** Every
  glyph is 128 bytes in the frame's list with its place in the window written
  into it, so a screen that moved was written again and sent to the GPU
  again, 700 kB a line. Now a row that was drawn before stays in the GPU's
  memory as it was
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

  All of it together, 0.5.1 against 0.6.0 and three other terminals: a
  1600×1000 window of coloured text with a few hundred lines of history, the
  stock look, 60 changes a second, medians of 5 (`tools/bench/frames.py`, on
  twelve cores with a load of ten from other work). CPU time is every thread
  of each terminal, the GPU driver's and the kernel's share included:

  | CPU, ms a second | 0.5.1 | 0.6.0 | alacritty | kitty | foot |
  |---|---:|---:|---:|---:|---:|
  | one cell changing (a spinner) | 89 | 29 | 33 | 29 | 27 |
  | typing, a character a frame | 114 | 37 | 45 | 36 | 29 |
  | scrolling, 60 lines a second | 144 | 41 | 33 | 39 | 35 |

  | instructions, M a second | 0.5.1 | 0.6.0 | alacritty | kitty | foot |
  |---|---:|---:|---:|---:|---:|
  | one cell changing (a spinner) | 426 | 40 | 209 | 32 | 3 |
  | typing, a character a frame | 477 | 44 | 211 | 30 | 3 |
  | scrolling, 60 lines a second | 1022 | 60 | 210 | 50 | 78 |

  hand is level with kitty now. foot, which draws without the GPU, uses the
  least CPU for a spinner and for typing, alacritty for scrolling. What is left
  is spread thin: no function of hand's takes more than about two per cent of
  a frame. CPU time depends on what else the machine does: with a load of
  eighteen the GPU terminals here took two to three times as long, and hand 9
  to 28 per cent longer than kitty.
- **A screen of coloured cells is two GPU passes, not seventeen.** A program
  that owns the screen and gives every cell a background (an editor with a
  theme, a file manager) had each row's backgrounds drawn over the text of
  the row above, so the frame went to the GPU as a pass a row until the
  passes ran out, was planned anew every frame and presented whole. Every
  row's backgrounds are drawn now, then every row's text: the backgrounds'
  pass and the text's (four with a cursor), and only what changed is
  presented. A letter that reaches a pixel into the row below is no longer
  cut off where that row has a colour, and every row's letters have the same
  edges: below the first few rows the passes had run out and text was
  blended the way shapes are, a shade off. 1600×1000 of such a screen with one
  cell changing 60 times a second: 166 → 146 M instructions a second (kitty
  takes 20 to 40 for it, and half to four fifths of hand's CPU time: what is
  left is spread thin here too). A plain screen costs what it did, and so does a
  screen whose every row is redrawn every frame (830 → 809 M; kitty 509)
  (`tools/bench/frames.py`, `LOADS="bg tui"`, medians of 3).
- **A flood in one tab on another machine no longer holds up the others
  there.** Every tab of a machine comes through one ssh stream, so what one
  tab has on its way is in front of the next tab's next byte. hand kept up to
  8 MB of a flooding tab in that stream (a 4 MB window, and 4 MB more waiting
  in the bridge on the far side, moved a megabyte at a time for every 64 KB
  ssh took). On a 100 Mbit/s LAN, with one tab running `seq` without end and
  shown here: a key typed in another tab there echoed after 342 ms (worst
  709), and a third tab's 60 frames a second arrived in bursts up to 354 ms
  apart. Now 128 KB is in flight per tab, the bridge holds what one read
  brought, and the far keeper sends the tab with least to say first: the echo
  comes after 24 ms (worst 32), the frames at most 41 ms apart. Through a link
  of 1 MB/s the echo took a second and takes a quarter. The keeper also reads
  a flood into its own screen 256 KB at a time, not 2 MB (its loop stood
  still for 26 ms each time; now 4), and writes one tab to disk a turn, not
  every tab that printed at once (`hand --headless` suites keep and
  keep/places; with `HAND_LIVE_SSH=host`, over a real ssh).
- **A tab on another machine that prints faster than the link no longer
  stands still, and its screens no longer hold the other tabs up.** When a
  program outruns the link, the keeper there skips the link ahead with the
  screen as it is. That screen came with its whole history, in one frame: 170
  KB for ten thousand short lines, 1.7 MB for lines as wide as a wide window
  in colour, each one in front of every other tab's next byte. And once the
  program had run past such a screen before any output could follow it, the
  keeper waited for an ack that nothing was left to earn: the tab stood still
  for good, whatever the program printed after. On the same LAN, `yes` of a
  190-byte coloured line in one tab there: 4.4 MB arrived and then nothing;
  now it arrives at the link's 11.7 MB/s, a key in another tab echoes after
  22 ms (worst 23), and a third tab's 60 frames a second come at most 28 ms
  apart. A skip ahead is now the screen alone (9 KB), the history follows
  once, when the program has stopped or the link has caught up, in parts of
  64 KB that other tabs' output goes between, and it is taken at the end of
  what was printed rather than as much as 8 MB before it. Through a link of
  10 MB/s, 48 MB of such lines printed in a burst are on the screen here,
  with all ten thousand lines of history above the last, 1.3 s after the
  first (8.8 MB carried); a key beside it echoes after 23 ms, 138 with the
  0.6.2 keeper at the far end (suites keep/places and keep/robust;
  `HAND_CHECK_FAR=`/`HAND_CHECK_HERE=` put an older hand at either end).
- **On a slow or far link, a key's echo is not behind a flood by the
  link's speed.** 128 KB a tab on its way is 11 ms of that LAN and a fifth of
  a second of a megabyte a second (two windows' worth: a skip ahead started
  the count again with the last window still on its way). The far keeper now
  measures the link (a `ping` in its stream is a mark; the `pong` says all
  before it has arrived) and has on its way what the link carries in its
  round trip and 12 ms. Through `--slow-link` (a keeper's answers passed on at
  a rate, a megabyte of them taken ahead, optionally late by so many ms each
  way), a key typed in one tab there beside a flood in another, at uneven
  moments, median of 12 keys (worst), with the 0.6.2 keeper at the far end
  and with this one (one run of the old keeper, four of this one):

  | link | 0.6.2 there | now |
  |---|---|---|
  | 1 MB/s | 247 ms (268) | 6 to 10 ms (19) |
  | 100 KB/s | 3048 ms (3075) | 36 to 66 ms (91) |
  | 2 MB/s, 40 ms each way | 92 ms (211) | 87 to 110 ms (126) |
  | 10 MB/s, wide coloured lines | 142 ms (161) | 5 to 7 ms (12) |

  The flood still arrives at what the slow links carry (0.99 and 0.10 MB/s).
  On the far link it comes at 1.2 MB/s where the old keeper filled it (2.0):
  such a flood is one skip ahead after another, each owed an ack a round trip
  away, and the old keeper sent a screen with its whole history every time.
  The key there is no sooner than it was at the median, 80 ms of it being
  the trip. On the real LAN, the same checks as above, five runs: beside
  `seq`, a key after 9 to 13 ms (worst 22) and a third tab's 60 frames a
  second at most 30 ms apart, with one gap of 56 ms in one run of the five;
  beside the wide coloured flood, a key after 11 ms where it was 22 (worst 23,
  and one key of the 200 took 111), the flood at 11.6 MB/s as before, the
  frames at most 31 ms apart. The 56 is the link's, not hand's: every tab of
  a place comes through one ssh connection, one TCP stream, and a packet
  lost in it holds back all that is behind it. With plain ssh and no hand
  (`tools/bench/ssh_gaps.py HOST`; this LAN is Wi-Fi at the near end), 60
  frames a second for 4 s beside `yes` of a wide line in the same connection
  came with a gap over two frames in 4 of 11 runs (the longest 39, 71, 87
  and 280 ms, the flood down to 4 MB/s in the worst); beside the same flood
  in a second connection, in none of 7 (worst 31). hand 0.6.4 through its
  one link: 3 of 10 (37, 48, 59 ms), and in none of the ten did either
  keeper's loop take 25 ms for anything (it says so in its log when it
  does). What is on its way is bounded; a stream cannot deliver around a
  hole. The one key of 111 ms was not seen again in 400 more. No link over
  the internet was measured.
- **A Mac whose radio leaves the channel is not a link hand can smooth.** A
  MacBook on Wi-Fi (5 GHz, channel 36, -48 dBm) with AirDrop/Handoff's own
  network up (`awdl0` active): `ping -i 0.02` to it, 400 packets, some 55 of
  them over 30 ms, in runs -- every 25th or so is held 85 to 95 ms and the
  three after it 75, 54 and 33: nothing reaches the Mac for a tenth of a
  second, twice a second. With `awdl0` down the next 274 packets (5.5 s) had
  none over 30 ms, then macOS did something else to the same effect (held
  100 to 140 ms every 160) until it was up again. A tab there drawing 60
  frames a second beside a flood, hand 0.6.6 at both ends: gaps of 88 to
  113 ms, 0.52 s apart; a key's echo between them 4.6 ms at the
  median, 6.2 at the worst of 20. AWDL uses channels 6, 44 and 149: a
  router on one of those is said not to make the Mac leave it. Not tried.
- **A far link is filled, and a tab on it is not held to 128 KiB a round
  trip** (0.6.7). The 128 KiB this end let a far tab send ahead were, with
  a far keeper that measures its link, only what a round trip let through:
  640 KB/s at 200 ms. And that keeper put one mark after a turn's whole
  burst and waited a round trip for its answer, the link empty meanwhile. A
  keeper that measures is now given 2 MiB, and marks every frame or so: 9
  to 12 ms' worth stands in the link, where it was a burst of 12 and then
  nothing. Through `--slow-link`, 0.6.6's keeper at the far end and this
  one, this end the same, two runs each on a quiet machine: a program that
  says back what is typed, 1.2 MB/s for 2.5 s, over 8 MB/s that is 100 ms
  each way, has the last of it back 2.5 and 2.7 s after it was typed, and
  now 0.27 s both times; beside a flood over 2 MB/s that is 40 ms each way
  the flood comes at 1.19 and 1.21 MB/s and now 1.63, a key in the tab
  beside it after 85 and 89 ms at the median (worst 122, 125) and now 102
  and 105 (124, 125). On the links with no delay the flood is what it was
  and the key some 5 ms later at the median, no later at the worst: 1 MB/s,
  8 and 10 ms (15, 19) and now 14 and 15 (16, 21); 100 KB/s, 43 and 44 (86,
  88) and now 40 and 43 (77, 79); 10 MB/s of wide coloured lines, 10 and 11
  (14, 18) and now 12 and 13 (18, 20). On the real LAN (Wi-Fi at this end),
  0.6.7 at both ends, four runs: `seq` at 9.7 to 11.7 MB/s, wide coloured
  lines at 11.2 to 11.4, a key beside them after 11.3 to 12.8 and 9.6 to
  11.3 ms (worst of 40: 19.4 to 22.7, 18.2 to 20.6); a third tab's 60
  frames a second no two more than two frames apart in two of the runs, and
  in the others three gaps (34, 36, 62 ms) and one (58 ms) in the flood's
  first two seconds. (With three quarters of the 12 ms between marks and a
  quarter standing, that LAN carried 7.8 and 8.5 MB/s: the answers of a
  wireless link full the other way come later than 3 ms' worth lasts.) No
  link over the internet was measured.
- **A far link that loses packets** (0.6.8). `tools/bench/wan.sh`: a keeper
  here, a keeper "there", and between them a real ssh (compressed, as a
  keeper's link is) through a veth pair with `netem` on both ends, in
  namespaces of its own -- 30 ms each way, 20 Mbit/s, one packet in 200 lost
  each way unless said. The round trip is 60 ms. A key typed in a tab there
  beside another tab's flood, median of 12 (worst), two rounds of each of
  three floods (short lines; lines 180 wide in colour; 4 KB every ms), six
  links at the same time on a machine busy with other work, a Release
  build. By two links, as a keeper makes of a flooding tab by itself: 64 to
  71 ms (70 to 129), and 62 to 68 (78 to 351) with 0.6.7's keeper there. By
  one link: 101 to 154 ms (197 to 278), and 133 to 259 (168 to 795) with
  0.6.7's, whose keeper took the link to carry the most its last eight
  spans said for as long as it remembered them; 0.6.8's forgets them when
  every answer has come late for a tenth of a second. By one link with no
  packet lost: 64 to 94 ms (68 to 120) and 66 to 90 (74 to 124) with
  0.6.7's. What arrived of the floods, one link, packets lost: 0.45 and 0.80
  MB/s of short lines, 2.9 and 1.5 of wide ones, and plain ssh brought 0.7
  and 3.5 MB/s of the same two over the same link with nothing else in it
  (0.4 to 1.4 and 2.9 to 4.9 over the four links that lost packets: what TCP
  brings through such a link depends on which it loses); none lost: 3.2 and
  7.6 to 7.9 MB/s, plain ssh 2.9 and 12.0. A flood that outruns its link is
  skipped ahead in, screen by screen (THP §7): what arrives of it is not
  what the link carries. The live ssh checks through the same link (`LIVE=1`,
  one run): a third tab's 60 frames a second alone, one gap of more than two
  frames in 4 s (36 ms); with a flood in another tab, 2 gaps in 4 s and 7 in
  the next 8, the worst 194 ms, and a key's echo meanwhile 64 ms at the
  median, 75 at the ninth of ten, 144 at the worst of 40; with wide lines
  flooding, 21 gaps and 47, the worst 254 ms, the key 75, 220 and 403. No link over the
  internet was measured: this one is a real ssh over a real TCP on one
  computer, and what it loses and how long it is are numbers given to it.
- **A tab of another machine does not wait for this keeper's disk, nor
  behind another tab's lost packet** (0.6.5). Those measures all ran with
  no disk, as every check does. A keeper with one wrote each tab's file
  (screen packed, checksum, write, fsync) on the thread that carries such
  tabs to their windows: in one keeper's log, three hours of ordinary use,
  1214 turns of 25 ms or more, 1118 of them the disk (61 ms at the median, a
  tenth over 130, the longest 658). A keeper process now forks for each
  file; the child packs and writes, then becomes `hand keep --sync` for the
  fsync (a process that shares no memory with the keeper: while a copy of it
  lives, every page the keeper writes to is copied first). Through a keeper
  with a real disk, a far tab's 60 frames a second beside a flood there, 4 s
  windows, three runs each: 0.6.4, a gap over 34 ms in 5 of 6 windows (65
  gaps, the worst 207 ms; the keeper logged 40 slow turns, the disk's part
  up to 182 ms); 0.6.5 (before the fsync had a process of its own), in 2 of 6
  (5 gaps, worst 228 ms, not explained; 5 slow turns, the disk's part up to
  91 ms). A flooding tab also goes by a second ssh connection while another
  tab of its machine is open. Over `--slow-link` with stops (nothing carried
  for 1.2 s after each megabyte of a flood: a lost packet, made long), a
  key's echo beside the flood is 1139 to 1164 ms at the median by one link
  and 21 to 24 by two. On the LAN, HAND_KEEP_SECOND=0 against the default,
  three runs of six floods each in turn, 60 frames a second beside the
  flood: by one link a gap over 34 ms in 16 of 36 windows (64 gaps, worst 175
  ms), by two in 6 of 36 (10 gaps, worst 60 ms); a key's echo 11.6 and 10.0
  ms at the median; the flood 9.9 MB/s with either. Few runs, on a machine
  busy with other builds (load 20 to 30), and a bad stretch of the network
  fell in two of the one-link runs: plain ssh that night had a gap in 3 of 8
  runs with the flood in the same connection (worst 125 ms) and in 2 of 8
  with it in its own (53 ms). And the far keeper's measure of a link no
  longer stays where one late answer put it: held to 8 KB on its way, a
  near link ran empty between measures, each span started anew, and a flood
  ran at 7 MB/s on a LAN that carries 11.5 for that link's life.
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

<h1 align="center">hand</h1>

<p align="center"><b>Probably the most beautiful terminal in the world, and the fastest too.</b></p>

<p align="center">
  <a href="docs/demo.mp4"><img src="docs/img/demo.webp" alt="hand: scrolling, the minimap, hints, tabs and splits, and the colour schemes" width="800"></a>
  <br><sub><a href="docs/demo.mp4">the full demo, in sharp video</a></sub>
</p>

A terminal, and only a terminal. Open it and you get a shell, nothing in the
way. Tabs, splits, search, hints and copy mode are there when you reach for
them.

- **Beautiful.** A glass window over your desktop, blurred behind and lit at
  the edge. Text drawn sharp at any size, a cursor that glides, and all 913
  colour schemes, previewed live as you move through them.
- **Fast.** Drawn on the GPU every frame of the display. Trackpad scrolling
  follows your fingers 1:1 and coasts out like the system's own, through
  scrollback of any length, with a minimap to jump anywhere in it.
- **Knows your shell.** Prompts are marked, so a failed command gets a red
  mark in the gutter. You can jump prompt to prompt, copy a command's whole
  output, and see a running command's timer in a sticky header.
- **Asks before it hurts.** A multi-line or risky paste (`sudo`, `rm -rf`,
  `curl | sh`, control characters) shows every line first, flagged. Closing
  a tab or the window while something runs asks too. Both are configurable.
- **Everything is a setting.** `ctrl+,` opens the settings tab: every setting,
  edited live, from a table that also writes `hand.vibe`.

| | |
|---|---|
| ![the paste guard](docs/img/paste.png) | ![settings](docs/img/settings-panel.png) |

Built on [toe](external/toe) (the VT engine), [mayag](external/mayag) (the
GPU UI) and [vibe](external/vibe) (the config format). Linux (Wayland), macOS
and Windows.

## Keys

Every hand chord is `ctrl+shift+…`; plain `ctrl+…` goes to the program in the
terminal.

| keys | |
|---|---|
| `ctrl+shift+t` / `w` | new tab / close tab |
| `ctrl+tab`, `ctrl+pgup/pgdn`, `ctrl+shift+←/→` | previous / next tab |
| `alt+1` … `alt+9` | go to tab N |
| `ctrl+shift+pgup/pgdn` | move the tab |
| `⌘`/`ctrl`+click a link | open it in the system's browser |
| `ctrl+shift+f` | search the scrollback |
| `ctrl+shift+space` | hints: pick a URL / path / hash on screen |
| `ctrl+shift+m` | copy mode (vim keys through the scrollback) |
| `ctrl+shift+z` / `x` | previous / next prompt |
| `ctrl+shift+g` | copy the last command's output |
| `ctrl+shift+c` / `v` | copy / paste |
| `ctrl+=` / `-` / `0` | font size |
| `shift+pgup/pgdn`, `shift+home/end` | scroll |
| `ctrl+,` | settings |

## Settings

`ctrl+,` opens the settings tab. Every edit applies live and is saved to
`~/.config/hand/hand.vibe` (the file is generated from the settings table in
`src/config/settings.cpp`; every key is a setting). Colours come from all 913
[iTerm2-Color-Schemes](https://github.com/mbadolato/iTerm2-Color-Schemes);
regenerate the catalogue with `tools/gen_schemes.py`.

## Build

```sh
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target hand -j12
./build/hand                              # the terminal
./build/hand --headless --last-resort     # the self-test (also: ctest)
./build/hand --png out.png --shot tabs    # a screenshot (tabs, settings, find, ...)
tools/demo.sh docs/demo.mp4               # film the demo tour (src/cli/demo.cpp)
```

## How it is built

One Elm-style program. The state is plain typed data, every event is one
leaf of a closed tree of message types, and `update` is the only place state
changes. The code is in three layers, each a library that can only include
the ones below it:

```
core ◀─ config ◀─ app (update, input, view) ◀─ hand (main, run modes)
```

`ctest` runs the headless self-test (real shells on real ptys)
and the `layering` lint, which fails on an upward include or an anonymous
model edit. The details are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

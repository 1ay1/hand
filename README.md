<h1 align="center"><img src="res/wordmark.svg" alt="hand" height="56"></h1>

<p align="center">
  <b>A terminal, and only a terminal.</b><br>
  <b>Probably the most beautiful in the world. Definitely the fastest.</b><br>
  <sub>Fastest at 11 of vtebench's 12 workloads against ten other terminals. <a href="docs/benchmarks.md">See the benchmarks.</a></sub>
</p>

<p align="center">
  <a href="https://github.com/1ay1/hand/releases/latest"><img src="https://img.shields.io/github/v/release/1ay1/hand?color=2ec4b6" alt="latest release"></a>
  <a href="https://github.com/1ay1/hand/actions/workflows/ci.yml"><img src="https://github.com/1ay1/hand/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="MIT"></a>
  <img src="https://img.shields.io/badge/macOS%20%C2%B7%20Linux%20%C2%B7%20Windows-555.svg" alt="macOS, Linux, Windows">
  <img src="https://img.shields.io/badge/C%2B%2B-26-00599C.svg" alt="C++26">
</p>

<p align="center">
  <a href="docs/demo.mp4"><img src="docs/img/demo.webp" alt="hand in motion: trackpad scrolling, the minimap, hints, tabs and splits, the colour schemes" width="860"></a>
  <br>
  <sub>52 seconds, unedited, every frame drawn by hand. <a href="docs/demo.mp4"><b>Watch it sharp ▸</b></a></sub>
</p>

---

Most terminals make you choose: pretty, or fast. Pretty ones lag, fast ones
look like 1985. **hand refuses to choose.** It is a GPU-drawn glass window
where every pixel is considered, and it never makes you wait for it.

It is a terminal, and only a terminal. No AI sidebar, no account, no
workspace manager. Open it and you get a shell, with nothing in the way.

## Beautiful

- **Glass.** A translucent window over your desktop, blurred behind and lit
  at the rim. Four looks (`solid`, `glass`, `frosted`, `clear`), or tune
  opacity, blur and sheen yourself.
- **Type, done right.** Sharp text at any size, real ligatures, Nerd Font
  icons, and a font picker that shows every monospace face on your machine.
- **A cursor that moves.** It glides from cell to cell and leaves a soft
  trail behind it. Add ripples, pixie dust or fireworks as you type, if
  that's your thing.
- **1,298 colour schemes**, the whole [iTerm2-Color-Schemes](https://github.com/mbadolato/iTerm2-Color-Schemes)
  catalogue, previewed live as you arrow through them, and a theme editor to
  make your own.
- **Motion everywhere.** Tabs slide in, panes open from the edge, new output
  fades up. All of it eased, all of it optional.

## Fast

- **The fastest on [vtebench](https://github.com/alacritty/vtebench)** at
  eleven of its twelve workloads, against ten other terminals (alacritty,
  kitty, ghostty, wezterm, foot, rio, konsole, xterm, st, contour), and by
  far the best overall. Output a line at a time 3.5–5× faster than the
  next best, a busy full-colour screen twice as fast as anyone, CJK on par
  with the best. [The numbers, and how to run them yourself.](docs/benchmarks.md)
- **Floods never freeze it.** `cat` a huge file of anything, CJK included,
  and keys still land at once.
- **Drawn on the GPU** (Metal on macOS) every frame the display shows.
- **Trackpad scrolling that follows your fingers 1:1** and coasts out like
  the system's own, through scrollback of any length.
- **A minimap** of your whole history at the edge: hover to peek anywhere,
  click to jump there. Every part of it is a setting (Settings → Terminal, or
  `scrollback { minimap_* }` in hand.vibe): when it opens (on hover, always,
  never), how wide, and whether it draws the text, the command stripes, the
  prompt lines and the search hits.
- **A live tail.** Scroll back while a build runs and its newest lines stay
  in view at the bottom.

<table>
  <tr>
    <td><img src="docs/img/panes.jpg" alt="tabs and splits: htop, vim and more side by side"></td>
    <td><img src="docs/img/minimap.jpg" alt="scrolled back through git history with the minimap"></td>
  </tr>
  <tr>
    <td align="center"><sub>Tabs and splits. The panes you're not in dim.</sub></td>
    <td align="center"><sub>Scrollback, the minimap and the live tail.</sub></td>
  </tr>
  <tr>
    <td><img src="docs/img/hints.jpg" alt="hints: every link, path and hash on screen gets a label"></td>
    <td><img src="docs/img/schemes.jpg" alt="the settings tab, previewing colour schemes"></td>
  </tr>
  <tr>
    <td align="center"><sub>Hints: open or copy any link, path or hash without the mouse.</sub></td>
    <td align="center"><sub>Every setting, live. Schemes preview as you move.</sub></td>
  </tr>
</table>

## Smart

- **Knows your shell.** Every prompt is marked in the gutter, and a failed
  command's mark turns red. Jump prompt to prompt, copy a command's whole
  output in one key, and see a running command's timer.
- **Hints.** Press `⌃⇧Space` and every URL, path and git hash on screen gets
  a label. Type it to open or copy.
- **Find and copy mode.** Search the scrollback, or walk it with vim keys.
- **Select, then act.** Select text with the mouse and a small chip offers
  copy, find or open.
- **Guards your paste.** A multi-line or risky paste (`sudo`, `rm -rf`,
  `curl | sh`, control characters) shows you every line first, flagged.
- **Speaks modern terminal.** Kitty graphics and keyboard protocols, sixel,
  OSC 8 hyperlinks, OSC 52 clipboard, OSC 133 prompts, synchronized output,
  undercurl and coloured underlines.

## Keys

On macOS, hand's chords use `⌘`, as in Terminal and iTerm. On Linux and
Windows they're `ctrl+shift+…`, so plain `ctrl+…` always reaches the program
you're running.

| | macOS | Linux / Windows |
|---|---|---|
| new tab / close | `⌘T` / `⌘W` | `ctrl+shift+t` / `w` |
| next / previous tab | `⌘⇧]` / `⌘⇧[` | `ctrl+tab` / `ctrl+shift+tab` |
| tab N | `⌘1` … `⌘9` | `alt+1` … `alt+9` |
| split beside / below | `⌘D` / `⌘⇧D` | `ctrl+shift+e` / `o` |
| pane that way | `⌘⌥←↑↓→` | `ctrl+alt+←↑↓→` |
| zoom the pane | `⌘⇧↩` | `ctrl+shift+enter` |
| find | `⌘F` | `ctrl+shift+f` |
| hints | `⌃⇧Space` | `ctrl+shift+space` |
| copy mode | `⌃⇧M` | `ctrl+shift+m` |
| previous / next prompt | `⌘↑` / `⌘↓` | `ctrl+shift+z` / `x` |
| copy last output | `⌃⇧G` | `ctrl+shift+g` |
| font size | `⌘=` / `⌘-` / `⌘0` | `ctrl+=` / `-` / `0` |
| settings | `⌘,` | `ctrl+,` |

## Settings

`⌘,` (`ctrl+,`) opens settings in a tab. Every change applies as you make it
and is saved to `~/.config/hand/hand.vibe`, a plain text file you can also
edit by hand:

```
font {
  family "JetBrains Mono"
  size 14
}
colors {
  scheme "Catppuccin Mocha"
}
window {
  look glass
}
motion {
  effect pixiedust
}
```

**Your own themes.** The Theme page edits every colour of the scheme in use,
live in a sample terminal. **Randomize** (`ctrl+r`) makes a whole new scheme,
dark or light, every colour readable on its paper; *From this colour* tints
one around the colour you are editing. The picker is a design tool's: a
saturation × value square and a hue slider in Okhsv (perceptual, so a hue
holds as it pales or darkens), shades of the colour a click away, its hex and
its Oklch, Okhsv and RGB values, and its contrast where it is read (a WCAG
ratio and an APCA Lc). Fix contrast and brights-from-normals act on the whole
palette, and every edit can be undone. The keyboard works too: arrows pick a
colour, shift+arrows turn its hue and value, alt+arrows its saturation. Paste
a scheme copied from another terminal (kitty, Ghostty, Alacritty, Windows
Terminal, an iTerm2 `.itermcolors` file, base16, Xresources) and it becomes a
theme of your own; Copy puts yours on the clipboard. Changing a catalogue
scheme makes a theme of your own from it, saved beside your settings as its
base and the colours you changed (the rest follow the catalogue, fixes
included); `palette [...]` sets all sixteen at once:

```
colors {
  scheme "Night Owl Mine"
}
themes {
  "Night Owl Mine" {
    base "Night Owl"
    background "#011627"
    selection "#1d3b53"
    bright_cyan "#7fdbca"
  }
}
```

hand's schemes keep black and bright black quiet on a dark background (about
1.3:1 and under 3.2:1), as well-made schemes do. Programs paint surfaces with
them: cmatrix's screen, and the meters, selected rows and headers of btop,
fzf, lazygit or rockbottom. 529 upstream dark schemes set one of them to a
light grey, which turns every such surface into a light slab. The Theme page
flags a theme like that and fixes it in one click.

**Light by day, dark by night.** Give a scheme a pair from the other side and
hand follows the desktop as it turns, live, in every tab: the XDG portal's
colour scheme on Linux (GNOME, KDE, Hyprland, sway...), Auto appearance on
macOS, and the apps' light/dark setting on Windows. Programs that ask (mode
2031: Neovim, Helix) are told when it changes, and `CSI ? 996 n` answers from
the scheme in use.

```
colors {
  scheme "Catppuccin Mocha"
  pair "Catppuccin Latte"
}
```

**Black is the paper.** Programs like cmatrix and many TUIs paint their
background in ANSI black (`ESC[40m`), not the terminal's own background. On a
dark scheme hand draws that black as the window's background, so it matches
and stays see-through on a translucent window (kitty's
`transparent_background_colors`, on by default). `colors.black_is_paper false`
gives the scheme's black, opaque.

**Panels are quiet, their text is not.** A TUI's native theme (rockbottom,
btop, many others) paints its selected row, chips, headers and meter grooves
in ANSI bright black (`ESC[100m`). Most schemes make bright black a readable
grey for dim *text*, so as a *background* it turns into a grey slab. On a dark
scheme hand draws a bright-black background as a quiet tint of the paper (at
most 1.45:1, about what a hand-tuned kitty scheme gives) and leaves bright
black text as the scheme has it, so both work. `colors.quiet_panels false`
gives the scheme's bright black.

**Text never vanishes into its ground.** When a program draws text in a
palette colour on a palette background it disappears into (a grey label on a
grey chip, which happens whenever a scheme's bright black doubles as a TUI's
panel), hand lifts the text to readable and keeps its hue, as Windows
Terminal's `adjustIndistinguishableColors` does. Colours a program names
exactly (true colour) and drawn shapes (box drawing, blocks, braille) are left
alone. `colors.distinguish false` turns it off.

**Faint text dims evenly.** SGR 2 text is mixed toward the colour behind it in
Oklab, so every hue dims by the same perceived step, and faint text on a
program's panel dims toward the panel. `colors.faint` (default 0.6) sets how
much of it shows, like kitty's `dim_opacity`.

## Install

Grab hand for your platform from the [**latest release**](https://github.com/1ay1/hand/releases/latest):

- **macOS** (Apple silicon, Intel): `.dmg`
- **Windows** (x64, ARM): a per-user `-setup.exe` (no admin needed), or a `.zip` with a single `hand.exe`
- **Linux** (x86_64, aarch64): `.deb`, `.rpm`, Arch `.pkg.tar.zst`, or a `.tar.gz` for anything else

On macOS, hand isn't notarized yet. Run
`xattr -dr com.apple.quarantine /Applications/hand.app` once, before opening
it the first time.

## Build

hand is written in C++26 and needs a recent clang (Homebrew's `llvm` on
macOS, clang 22 on Linux) or MSVC.

```sh
git clone --recursive https://github.com/1ay1/hand
cd hand
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target hand
./build/hand
```

## Under the hood

hand is one Elm-style program. All of its state is plain typed data, every
event is a message, and `update` is the only place state changes. That's what
keeps a terminal this animated predictable. It stands on three libraries built
alongside it:

- [**toe**](external/toe), the VT engine
- [**mayag**](external/mayag), the GPU UI toolkit it draws with
- [**vibe**](external/vibe), the config format

`ctest` runs a headless self-test that drives real shells on real ptys and
checks what hand draws. The design is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md),
and `tools/demo.sh` films the demo above from a script
([src/cli/demo.cpp](src/cli/demo.cpp)).

## License

[MIT](LICENSE)

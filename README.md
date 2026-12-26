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
- **A cursor that moves.** It glides from cell to cell and trails a comet
  behind it on a jump. Add ripples, pixie dust or fireworks as you type, if
  that's your thing.
- **Full-screen programs fill the window.** The bars of Emacs, vim and the
  like run on through the padding to the window's edges (`window.extend`).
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

## Tabs and panes that move

Every shell can go anywhere in the window and keeps running while it moves:
the program, its screen and its scrollback come along. It only notices the
new size. You don't need to learn anything first: the window shows you.

- **Twelve tab styles,** picked from a list in Settings → Tabs (`tabs { style }`),
  top or bottom. Mono cells: `line` (the default, tmux-like), `powerline`,
  `tmux` (its green bar of `1:zsh*`). Cards: `pill`, `browser` (the active
  tab opens into the terminal), `slant` (angled tabs that overlap like a
  stack of cards), `segment`, `capsule`
  (each tab a chip in its own colour). Bars: `underline`, `flat`, `minimal`,
  `neon` (a glowing bar). Every style takes its colours from the colour
  scheme, down to the close buttons, which light in the scheme's red. With
  `tabs { title folder_program }` (the default) a tab says its folder and
  what runs there: `hand · nvim`.
- **Tabs that fit.** However many tabs and however narrow the window, every
  tab stays on the strip. Each one gives up words in order: the program
  first, then the end of the folder name, then all but a short word or its
  number. Hover a shortened tab for the whole name.
- **A new tab opens next to the one you are in,** not at the far end of the
  strip. `tabs { new_tab end }` (Settings → Tabs) puts it last instead.

- **Right-click anything.** A pane's menu splits it, zooms it, moves it to
  a new tab or into any other tab, brings your last tab in beside it, and
  opens arrange mode. A tab's menu puts it beside the tab in front, side by
  side or stacked. Every entry shows its shortcut, so the menu teaches the
  keys as you use it. (A program that takes the mouse, like vim, keeps
  right-click; `shift`+right-click still opens the menu.)
- **Drag a pane by its grip.** Each pane of a split has a small handle at
  the top. Drag it onto another pane: the half it will take lights up, on
  the side nearest the pointer. Drop it in the middle of a pane and the two
  swap places. Drop it on the tab bar and it becomes a tab of its own.
- **Drag a tab onto a pane.** Pull a tab down off the strip and the window
  shows the tab you came from. Hover any pane and a preview shows the half
  your tab will take. Let go and it docks there as a split, with any panes
  it already had. Drag it back to the strip, or let go off the panes, and
  nothing changes. A chip at the pointer always says what letting go will do.
- **Arrange mode** (`⌘⇧A` / `ctrl+shift+a`, or *Arrange panes…* in the
  menu). The shells step back and every pane becomes a card you can click to
  select or drag to move. A toolbar along the bottom has a button for every
  action (split, zoom, to a new tab, close, even sizes, rotate, flip, send
  to tab N, bring a tab in), each with its one-key shortcut, so you can click
  or type. Arrows (or `hjkl`) move the focus, `⇧`+arrows swap, `ctrl`+arrows
  resize. `esc` when done; nothing reaches your shells in the meantime.
- **Or skip the mouse.** `⌘⇧J` / `ctrl+shift+j` brings the last tab you
  used in beside you. `⌘⇧3` / `alt+shift+3` sends the pane you're in to
  tab 3. `⌘⇧B` / `ctrl+shift+b` breaks it back out into a tab of its own.
- **Tips, once.** The first time you split or open a second tab, a short tip
  says what you can do next. Turn tips or grips off in Settings → Tabs & panes
  (`panes { tips grips }` in hand.vibe).

<table>
  <tr>
    <td><img src="docs/img/panes.jpg" alt="tabs and splits: htop, vim and more side by side"></td>
    <td><img src="docs/img/minimap.jpg" alt="scrolled back through git history with the minimap"></td>
  </tr>
  <tr>
    <td align="center"><sub>Tabs and splits. Drag a tab onto any pane to dock it there.</sub></td>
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
  OSC 8 hyperlinks, OSC 52 and OSC 5522 clipboard (images too), OSC 133 prompts, synchronized output,
  undercurl and coloured underlines.

## SSH

`⌃⇧H` (`ctrl+shift+h`, or the `⌄` beside `+`) opens your hosts in a tab,
like the settings: everything in `~/.ssh/config` (Include, globs, first value
wins, as ssh reads it), `known_hosts`, and hosts you add yourself.

- **Organise them.** Pin, tag, sort into folders with shared defaults (user,
  port, jump host, key), mark production. Import PuTTY and MobaXterm sessions.
  hand's notes live in `hosts.vibe`; your `~/.ssh/config` is never written.
- **Connect your way.** `⏎` opens the host in a new tab, `⇧⏎` in a pane
  beside the one you came from, `⌥⏎` types the ssh at that tab's prompt.
  Type to filter, then `⏎`.
- **Tunnels, live.** Each `-L`/`-R`/`-D` forward shows whether it is up, and
  who holds the port when it is not.
- **One login per host.** Connections are shared (ControlMaster), so a new tab
  or split on a host opens at once with no second password. A new tab from an
  ssh tab is another shell on that machine, in the same folder.
- **Keys go out the moment you press them.** OpenSSH 9.5+ holds every key
  for up to 20 ms and sends decoys (`ObscureKeystrokeTiming`); measured on a
  LAN that is 12 ms median from key to echo, against under 2 ms in hand,
  which turns it off and marks the connection interactive (`IPQoS ef`, the
  fast lane on Wi-Fi). Your `~/.ssh/config` wins wherever it sets either.
- **Tabs that say where.** An ssh tab is named for its machine and folder,
  shows its round trip, and a production host is framed in red; pasting
  several lines into one always asks first.
- **Drops don't lose your place.** When a link dies the tab stays with its
  scrollback and reconnects by itself (at once, then 1, 2, 4 … 30 s apart); `⏎` tries now.
  Like every tab, an ssh tab lives on in hand's keeper when the window closes.
- **Tabs that live on the host.** When hand is installed there too (on its
  PATH or in `~/.local/bin`), an ssh tab's shell runs in *that* machine's
  keeper instead (`ssh.keep_there`, on with `tabs.keep`): closing hand, a
  reboot here or a dead network cost nothing there, and connecting to the
  host again brings its tabs back, screens and all. A host without hand, or
  with its own command or tunnels, is a plain ssh tab. A password, a
  passphrase, a one-time code or a new host key is asked in a sheet in the
  window (dots, never the text). A password or a passphrase that let ssh in
  is asked once a session: the keeper holds it in memory (never on disk,
  no keyring needed) and gives it again when that link is made again, so a
  dropped network comes back by itself. One that stops working is
  forgotten and asked for; `HAND_KEEP_REMEMBER=0` turns this off. A tab
  there that floods while another tab of that machine is open goes by an
  ssh connection of its own until it stops: one connection is one stream,
  and a packet lost under the flood would hold the other tab's bytes too.
  It is made without asking you anything (a key, an agent, or the password
  the keeper already has; else it is not made), and `HAND_KEEP_SECOND=0`
  turns it off.
- **Tabs you left open come with you.** Connect to a machine where hand is
  still open and it names the tabs in that window and offers them:
  `ctrl+shift+r` brings them here, screens and history included (the menu
  has each one, too). The hosts page lists every tab that runs on a machine
  -- in this window, put away, open in a window there -- and a click goes
  to one or brings it here. The window there lets go and says where they
  went; back at it, `enter` takes a tab back, and a tab the other computer
  has let go of since (it slept, its window closed) carries on by itself as
  soon as you are at the window. Nothing is taken from a window that does
  not answer.
- **Live at both places.** A tab that another window or another computer
  shows is not a dead still here: the window you left keeps following it,
  its screen moving as you type over there, with one line at its foot --
  **live · open on laptop · take back**. Sit down at it and type: the tab
  comes to the keyboard you are at, and what you typed goes with it; `enter`
  takes it back without typing anything. Looking costs the window that has
  it nothing. All of it is yours to set (Settings → Tabs, or `tabs { }`):
  `mirror` (off: a still and a card, as before), `type_takes` (off: only
  `enter` takes a tab back, and nothing typed reaches a tab someone else
  has), `glance` and `preview` for the page below.
- **Every tab, on one page.** `ctrl+shift+l` opens a tab that lists every
  tab that runs: this window's, another window's, the ones in the
  background, the ones another computer shows, and the tabs on each machine
  you reach -- each by its title, with where it is shown now and the last
  line on its screen, kept up as it prints. Type and the list narrows to
  the tabs whose name, folder or machine matches -- or whose screen has the
  word on it, wherever they run ("which tab was that error in?"). Beside the
  list is the selected tab as it is this moment, live: its screen, where it
  is shown, its folder and size -- on another machine too, and without
  taking it from the window that has it (a look costs that window nothing,
  and a still tab costs the network nothing). `enter` goes
  to one or has it here (a window that has it is asked, and lets go) and
  the page goes; `shift+enter`, or the button on a machine's line, has every
  tab of that machine here at once, and `ctrl+enter` (`⌘↩`) gives them a
  window of their own (`hand --tabs-of dev` from a shell does the same).
  A tab on another machine is named for its folder and program there, and
  a machine reached under two names is listed once. Type to narrow it -- or a host's name:
  a machine with no link yet gets a row that links it (no tab is opened
  there), and its tabs are listed. A machine whose hand is too old to hand
  a tab over says so, with a button that puts this hand there.
  The list scrolls, by the wheel or its bar, under the line of the machine
  you are looking at. A machine lists only the tabs that run on it: to see
  a third machine's, link that one.
  The other computer's page says the same of the same tabs, from its side.
- **...and managed from it.** Nothing has to be opened to be dealt with.
  `del` ends a tab where it runs -- on this computer, in another window,
  on another machine -- asked twice: the first press says so on its row
  (**del again ends it**), the second does it, and `esc`, moving on or
  three seconds take it back. `ctrl+b` puts a tab of this window in the
  background, running on. `alt+enter` gives a tab a window of its own (the
  window that shows it lets go). `tab` marks a row and moves on, as in
  fzf (`shift+tab` unmarks, `ctrl+a` marks all, a click on a row's dot or
  `ctrl`+click does too), and then `enter`, `del`, `ctrl+b` and
  `alt+enter` act on everything marked: three tabs from two machines into
  one new window is `tab tab tab alt+enter`. With the pointer, each row
  has a **×**. **end all** on a machine's line (`shift+del`) ends every
  tab of that machine, asked twice too -- of this computer, the ones in
  the background -- and **unlink** lets go of the machine: its tabs run on
  there, and are listed here no more. From a shell: `hand keep --end ID` (ids as `hand keep
  --status` lists them), `hand --tab '#ID'`.
- **Even a reboot.** The keeper keeps every tab on disk (owner-only, in
  `~/.local/state/hand/keep`; `HAND_KEEP_DISK=0` turns it off). After a
  reboot each tab comes back with its whole screen and history, a dim line
  saying it restarted, and a fresh shell in the folder it was in. Tabs on
  another machine come back still running, and pick up what they printed
  meanwhile; when *that* machine reboots, its tabs go on here with a new
  shell there. A link that hangs without breaking is noticed in 15 s, and
  keys typed as a link died are never typed late: hand says how many did
  not arrive. All of it is the open [Tab Hosting Protocol](external/toe/docs/THP.md).
- **Your clipboard, over ssh.** A program on the far side reads what you
  copied here, images included: xibe's `ctrl+v` pastes your screenshot,
  vim's `"+p` your text. hand answers OSC 52 and kitty's OSC 5522 (every
  MIME type, writes too, and paste events with a one-time password). A read
  right after you press a paste key in that tab goes through at once;
  anything else asks you first, saying what is on the clipboard but never
  what it says (`confirm.clipboard_read`: ask, allow, never).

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
| join the last tab in as a split | `⌘⇧J` | `ctrl+shift+j` |
| send the pane to tab N | `⌘⇧1` … `⌘⇧9` | `alt+shift+1` … `alt+shift+9` |
| break the pane out to its own tab | `⌘⇧B` | `ctrl+shift+b` |
| arrange mode | `⌘⇧A` | `ctrl+shift+a` |
| find | `⌘F` | `ctrl+shift+f` |
| hints | `⌃⇧Space` | `ctrl+shift+space` |
| copy mode | `⌃⇧M` | `ctrl+shift+m` |
| previous / next prompt | `⌘↑` / `⌘↓` | `ctrl+shift+z` / `x` |
| copy last output | `⌃⇧G` | `ctrl+shift+g` |
| font size | `⌘=` / `⌘-` / `⌘0` | `ctrl+=` / `-` / `0` |
| hosts | `⌃⇧H` | `ctrl+shift+h` |
| every tab that runs | `⌘⇧L` | `ctrl+shift+l` |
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
live in a sample terminal. **Randomize** (`ctrl+r`) makes a whole new scheme
in one of two dozen moods (synthwave, phosphor, aurora, sakura, ...),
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

hand's schemes are upstream's, colour for colour: a scheme looks the same in
hand as in any other terminal.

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

**Colours are the program's.** A background a program names (ANSI black,
bright black, any palette entry or an exact colour) is drawn as the scheme
has it, the way xterm, kitty and Ghostty draw it: hand never repaints a
program's panels. The settings below adjust only how text reads.

**Text never vanishes into its ground.** When a program draws text in a
palette colour on a palette background it disappears into (a grey label on a
grey chip, the same slot as both), hand lifts the text to readable and keeps its hue, as Windows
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

# hand — architecture

hand is one Elm-style program on mayag (the GPU UI), with toe as its VT
engine. This page is the map and the rules. When code and this page disagree,
fix one of them in the same commit.

## The hierarchy: hand → mayag → jaal

```
  hand    the terminal: names mayag only, through its public surface
    │       <mayag/mayag.hpp>, <mayag/widget/...>, <mayag/core/event.hpp>
    ▼
  mayag   the GPU UI: widgets, theme, the window host. It reaches jaal only
    │       through jaal's public API, and re-exports what an app needs under
    │       its own names: Cmd, Sub, Sink, CoOwned, Shared, Guarded, Sendable,
    ▼       Sync, MAYAG_SYNC / MAYAG_SENDABLE / MAYAG_FROZEN
  jaal    the runtime: the loop, tasks, streams, the thread-safety concepts;
            names nothing above it
```

Each arrow is one-way and checked by ctest on every hand build:

| test | wall |
|------|------|
| `layering` | hand's own layers (below). hand never names jaal (no include, no `jaal::`, no jaal macro), never includes mayag's internals or `mayag::detail`, and `core` never pulls in the mayag runtime |
| `mayag_layering` | mayag's layers, and only mayag's runtime glue includes jaal |
| `mayag_uses_jaal_public_api` | mayag never reaches into `jaal::detail` or jaal's private keys |
| `jaal_upward` | jaal never names mayag or hand |
| `concurrency_*`, `mayag_concurrency` | jaal's own banlist over hand and over mayag (next section) |
| `one_hand`, `mayag_one_look` | one source on every platform (next section but one) |
| `one_runtime` | hand runs no program, opens no socket and waits on nothing by the OS's own calls: jaal has the one fork, reaper and wait, and hand names them through `<mayag/core/os.hpp>` (`hand::proc::run`, `Channel`, `spawn_detached`, `Pty`, `hand::ipc`, the keeper and its relay are built on it). What is left -- Windows' named pipe and ConPTY, the keeper's signal handlers, its flock, the self-test's own fakes -- is granted line by line in `tests/allow_runtime.txt`, and a grant only shrinks |

## One source on every platform

hand is written once for macOS, Linux and Windows. What genuinely differs
between them lives in ONE seam, and everything above it decides from data --
the pattern Ghostty (`ctrlOrSuper`), Electron (`CmdOrCtrl`) and VS Code
(`key` + `mac` override) use, so a default is defined once and never drifts
between three hand-kept keymaps.

| what differs | where it is decided | everything else reads |
|---|---|---|
| keyboard conventions (⌘ vs ctrl as the accelerator, ⌥/⌘ vs ctrl word/line motion) | `mayag::native_keymap()`, once | `Mods.keymap` on every key event, `Env.keymap` for hints |
| how a shortcut is written (⇧⌘P vs Ctrl+Shift+P) | `mayag::dsl::chord_text(chord)` | every hint is built from the chord it describes |
| how a shell quotes (sh, PowerShell, cmd) | `hand::shell_dialect(shell)` -- the SHELL's, not the OS's | `quote_word` (`core/shellword.hpp`) |
| the OS: pty, processes, home, time, files | `src/core` (`hand::plat`, `pty_*`, `proc_*`) | `plat::home_dir()`, `plat::local_time()`, ... |

Under that, the platform itself is a fact read ONCE per kind, for the whole
stack (hand, toe, mayag, jaal):

| fact | read from the compiler / build in | everyone else tests |
|---|---|---|
| OS, compiler, CPU, vector ISA | `jaal/meta/target.hpp` | `MAYAG_OS_*` `MAYAG_CC_*` `MAYAG_CPU_*` `MAYAG_ISA_*` (`<mayag/core/target.hpp>`) |
| toe's ISA and builtins (toe stands alone) | `toe/core/target.hpp` | `TOE_ISA_*`, `toe::prefetch_for_write`; `src/core/term.cpp` static_asserts it equals `MAYAG_ISA_*` |
| which renderers, which window system | `mayag/core/target.hpp` (from CMake's `MAYAG_WITH_*`) | `MAYAG_GPU_*`, and `MAYAG_WINDOW_*`: exactly one of cocoa / wayland / win32 / headless |
| which jaal backend (epoll, kqueue, poll, wait) | `jaal/platform/backend.hpp` | `platform/select.hpp`, and jaal's source list |
| the OS, for the build | asked OF those headers by a one-line compile (`jaal_target_is`, `cmake/JaalTarget.cmake`) | `MAYAG_SYSTEM` (apple / windows / freedesktop / other): mayag's backend table, hand's link lines |

Every derived name is always defined, 0 or 1, and a file that tests one
includes its header itself, so a missing include can never read as "not this
platform". The build asks the C++ rather than re-deriving the answer from
`WIN32` / `APPLE` / `CMAKE_SYSTEM_NAME`, because two copies drift: jaal's
source list compiled kqueue for every "*BSD" while its header chose poll on
one of them, and toe's SIMD scanner tested `__x86_64__ || __SSE2__`, which
MSVC defines neither of, so Windows silently ran the scalar loop.

Lints, each mutation-tested: `one_os` (no raw target macro outside the
readers; no `MAYAG_WITH_*` / `MAYAG_PLATFORM_HEADLESS` outside
`mayag/core/target.hpp`; the include rule), `one_os_cmake` (no `if()` on
the OS in any CMakeLists), `one_hand` and `one_look` (where a platform may
be branched on at all).

Because the keymap is data, the self-test presses BOTH conventions on every
machine: `mac` checks ⌘ chords (and that the PC's Super is left to the
desktop), `selection` checks all three shell dialects. A Linux CI run
exercises the Mac's bindings and the other way round.

`one_hand` (tests/one_hand.cmake) fails the build on a platform conditional
(`_WIN32`, `__APPLE__`, `__linux__`, ...) anywhere outside `src/core` and
`include/hand/core`, except the exact grants in `tests/allow_platform.txt`
(test fixtures and the process entry point, each with its reason). mayag's
`one_look` does the same for its graphics and keys; its only key decision is
`native_keymap()`.

When hand needs something only jaal has, it is added to mayag's vocabulary
first (for example `mayag::Sendable`, `mayag::Sync` and `MAYAG_SYNC`), never
reached around.

## Concurrency: race-free by construction

hand's app code has no threads, locks or atomics. Concurrency comes in three
shapes, and the compiler checks each one:

- **Background work** is a mayag `Cmd::task` or `Sub::stream`. Its body is
  captureless, every argument must be `Sendable` (owned, nothing borrowed),
  and it talks back only through a weak `Sink`. A stream stops when
  `subscribe` stops asking for it, and late messages from it are dropped.
- **Messages** cross threads, so `msg.hpp` ends with
  `static_assert(mayag::Sendable<msg::Any>)`. A pointer, view or
  `shared_ptr` in any leaf of the tree fails the build and names the field.
- **Shared mutable state** is a `mayag::CoOwned<T>`, which requires
  `mayag::Sync<T>`. There is one in hand: `OutputCredit`
  (`core/credit.hpp`), the pty reader's flow control. It travels inside
  each `Output`, and `update` gives it back when the bytes are fed, so at
  most one chunk is ever in flight. A firehose like `yes` is throttled by
  the kernel's pty buffer instead of the mailbox. Its Sync claim, with the
  reason, is in `msg.hpp`.

jaal's banlist runs over hand (`concurrency_src`, `concurrency_include_hand`).
`std::thread`, `mutex`, `atomic`, `detach`, `thread_local`, `async`,
`future`, `volatile` and bare sleeps appear nowhere in hand, on any OS, tests
included. What replaces them, all from mayag:
- a process-wide table behind one lock: `Cell<T>` (the keeper links, the
  ConPTY table, the idle ssh channels);
- one shared bit, also in a signal handler: `Flag`;
- a word in memory the keeper maps too: `shm::` (`core/ring.cpp`);
- helper threads for one call: `scope` (Windows' pipe drains);
- a wait: `delay_for` in a task or stream, `pause_for` elsewhere. Both abort
  under a lock.

The only grants in `tests/allow_raw_*.txt` are two `const_cast`s for `exec`'s
`char* const argv[]`.

The `_allowlist_tight` tests fail when a grant is no longer used, so the
lists can only shrink.

## Layers inside hand

```
            ┌──────────── hand (src/main.cpp + src/cli/) ────────────┐
            │  parses argv, loads fonts and config, picks a mode     │
            └───────────────────────────┬────────────────────────────┘
                                        ▼
            ┌──────────── hand_app (src/app/, src/view/) ────────────┐
            │  Model, Msg, update (per domain), input → Msg, view    │
            └─────────────┬─────────────────────────────┬────────────┘
                          ▼                             ▼
   ┌──── hand_config (src/config/) ────┐   ┌──── hand_ssh (src/ssh/) ──────────┐
   │  settings table, hand.vibe,       │   │  ~/.ssh/config, known_hosts,      │
   │  schemes                          │   │  hosts.vibe, imports, the shared  │
   └─────────────────┬─────────────────┘   │  connection (remote::)            │
                     │                     └─────────────────┬─────────────────┘
                     └──────────────────┬────────────────────┘
                                        ▼
            ┌──────────── hand_core (src/core/) ─────────────────────┐
            │ Term (toe glue), Pty, procs, shell integration,        │
            │ the OS seam, Palette, vocabulary types (types.hpp)     │
            └────────────────────────────────────────────────────────┘
                   every layer may use: toe, vibe, std, and mayag's public
                   headers (core: <mayag/core/...> only, no runtime)
                   no layer may use:    jaal, mayag internals
```

Each layer is a static library that links only what is below it
(`hand_layer(...)` in `CMakeLists.txt`). Headers share one `include/` root, so
`tests/layering.cmake` (ctest `layering`) checks every `#include` against the
graph and fails on an upward one, or on any mention of jaal.

| layer  | headers               | sources                | may include `hand/...` |
|--------|-----------------------|------------------------|------------------------|
| core   | `include/hand/core`   | `src/core`             | core                   |
| config | `include/hand/config` | `src/config`           | core, config           |
| ssh    | `include/hand/ssh`    | `src/ssh`              | core, ssh              |
| app    | `include/hand/app*`   | `src/app`, `src/view`  | everything             |

A lower layer that needs something from a higher one takes it as a parameter.

## The program

`hand::App` (`include/hand/app.hpp`) is a mayag/jaal program:
`init`, `update`, `on`, `subscribe`, `theme`, `view`.

### Model: a tree of plain typed data

```
Model                               the window
├── cfg, palette, metrics, time, …  window-wide
├── tabs       Tabs                 every Session, in strip order    model/tabs.hpp
├── session_ids SessionIds          hands out each new tab's id
├── strip      StripModel           ┐
│   ├── prev   SessionId            │ the tab in front before this one (join, tear-off)
│   └── tear   optional<TabTear>    │ a tab dragged off the strip, and its Dock
├── arrange    ArrangeModel         │ arrange mode: on, and its overlay's eased t
├── minimap    MinimapModel         │ model/chrome.hpp
├── settings   SettingsModel        │
├── dialog     DialogModel          │
└── toast      ToastModel           ┘

Session                             one shell: pty, term, scroll, selection, motion   model/session.hpp
├── copy       optional<CopyMode>   ┐ model/modes.hpp: engaged exactly
├── hint       optional<HintMode>   ┘ while the mode is on
├── panes      vector<Session>      ┐ the tab's other panes, and the tree that
└── layout     PaneTree             ┘ lays them out (only on the tab's slot)
```

The window is not a tab. `m.tab()` is the one in front; `m.at(i)` is any.
`Tabs` keeps two invariants by construction: it is never empty, and the tab
in front stays in front while others are inserted, closed or moved around it
(`insert`, `erase`, `move_active`, `select`, `find(SessionId)`). Handlers say
what they mean, and the self-test suite `tab_list` checks the invariants.

A handler that works on the front tab binds it once:

```cpp
App::Cmd App::update(Model& m, ScrollToLine s) {
    Session& se = m.tab();
    ...
}
```

A handler that may switch, open or close tabs keeps saying `m.tab()`, because
a reference taken before that would point at the wrong tab or at freed memory.

### Panes, and shells that move

A tab's slot holds its **focused** pane's Session. That Session also carries
the tab's other panes (`panes`) and the `PaneTree` that lays them out. So
`m.tab()` is always the pane the keys reach, and focusing another pane swaps
the two Sessions in the slot (`detail::focus_in_tab`). `m.session(sid)` and
`m.tab_of(sid)` find a shell wherever it is.

Moving shells around (`src/app/panes.cpp`) is built from two moves:

- **lift** takes shells out of where they are: a whole tab (`lift_tab`, which
  keeps its tree) or one pane of a split (`lift_pane`, where its neighbour
  takes over its room and, if needed, the focus).
- **graft** puts lifted shells in beside a pane, on a `Dir` side. That pane's
  leaf becomes a split, and the new room slides open from that side.

| message | is |
|---|---|
| `JoinTab{tab, into, side}` | lift a tab whole, graft it beside `into` |
| `MovePane{sid, into, side}` | lift one pane, graft it (a tab with one pane is a JoinTab) |
| `SendPane{sid, to}` | MovePane beside tab `to`'s focused pane, on its longer side (`auto_side`) |
| `BringTab{from}` | JoinTab of tab `from` into the front tab |
| `BreakPane{sid}` | lift one pane, into a new tab right after its own |
| `SwapPane` `RotatePanes` `EqualizePanes` `FlipSplit` | the front tab's tree rearranged in place |

Sessions move whole: pty, `Term`, scrollback, and the reader stream, which is
keyed by sid and so is never restarted. `fit()` resizes every grid, and the
drain tells each pty its new size. Nothing ever makes a pane smaller than
`kMinPaneW × kMinPaneH`: `fits_split` refuses the move and a toast says why.

**Tear-off** (`src/app/tabs.cpp`):

1. While a tab is held (`strip.drag_tab`), `on(MouseMove)` sends `TabDragAt`
   with the window position.
2. More than `kTearPx` past the strip, the tab tears (`strip.tear`). The
   window shows the tab it would join: the one in front at the press, else
   `strip.prev`.
3. `detail::dock_at` picks the pane under the pointer, and the side whose
   edge is nearest (the pane split along its diagonals).
4. `TabRelease` docks it with a `JoinTab`. A drop back on the strip, or off
   the panes, puts everything back.

The preview (`strip.dock_shown`, `dock_t`) eases in `Tick`.

**Arrange mode** (`m.arrange`) is a keyboard mode like copy mode.
`arrange_key` in `input_keys.cpp` turns bare keys into the messages above,
and `TextEvent`s are swallowed. The view draws its parts:

- `pane_marks` in `view/terminal.cpp`: the focus ring, a badge on each
  neighbour with the arrow key that reaches it (`detail::neighbour`, the
  same rule `FocusDir` uses), and the tear-off drop preview.
- `arrange_legend` and `torn_tab` in `view/overlays.cpp`.
- the tab strip shows its tab numbers.

A feature's state lives in its own struct, in its own header. A mode that may
be absent is an `optional`, never a `bool` next to its data.

### Msg: a closed tree of sums

```
Msg ─┬─ ShellMsg    Output Exited Spawned Probe Probed
     ├─ TabMsg      NewTab CloseTab SelectTab StepTab MoveTab TabPress TabDrag TabDragAt TabRelease
     ├─ PaneMsg     SplitPane ClosePane FocusPane FocusDir ResizePane ZoomPane Divider*
     │              JoinTab MovePane SendPane BringTab BreakPane SwapPane RotatePanes EqualizePanes FlipSplit
     │              PaneGrab PaneGrabAt PaneDrop
     ├─ ClockMsg    Blink Tick Clock (App::Second)
     ├─ TextMsg     Copy PasteReq Pasted CopyOutput CopyKey OpenUrl HintPick Dropped
     ├─ SearchMsg   SearchToggle SearchStep SearchKey SearchText
     ├─ ScrollMsg   ScrollBy ScrollLive ScrollTop ScrollToPrompt ScrollToLine JumpPrompt ClearScrollback
     ├─ SelectMsg   SelectBegin SelectExtend SelectOutput SelectEnd SelectClear
     ├─ PointerMsg  ReportPress ReportMotion ReportRelease HoverLink MinimapHover PointerLeft
     ├─ KeyboardMsg Typed Swallow ModifierDown FontZoom Compose ComposeEnd Focused Resized
     ├─ ModeMsg     ToggleCopyMode OpenHints CloseHints HintBackspace HintTyped ToggleArrange
     │              MenuOpen MenuPick MenuClose ArrangePick
     ├─ DialogMsg   Answer RememberToggle DialogFocus
     ├─ WindowMsg   RequestQuit WindowAct Panel ToggleSettings
     └─ Edit        a direct model edit -- the self-test and shots only
```

Input handlers (`src/app/input_*.cpp`) are pure: they read the model, decide
which message a key, click or drag is, encode any bytes, and return it. Every
change to the model is a named message with its own `update`. The `layering`
test rejects an anonymous `mayag::Edit` anywhere in `src/app` or `src/view`.

`include/hand/app/msg.hpp` defines each domain as a `std::variant` of leaf
structs, and `msg::Any` as a struct deriving from the variant of domains.
A leaf converts straight into `Msg` (`return NewTab{};`), because only one
domain holds it. jaal hands the whole `Msg` to the seam (below), which visits
it down to `update(Model&, Leaf)`. A leaf without a handler does not compile.

### The seam: time in, effects out

`App::update(Model&, Msg, Time now)` is the only update jaal calls (`Msg` is
declared `MAYAG_HANDLED_AS_GROUP`). Every step it:

1. stamps the step's time: `m.now`, and `m.wall_ms` (the wall clock read
   once at start, in `Env`, plus the steady time since). jaal reads the clock
   once per step; hand never does.
2. dispatches the leaf (`App::step`): a pure function of (Model, leaf).
3. drains what the step asked of the ptys (`App::drain`). A handler never
   touches a pty. It appends to `se.input`, sets `se.launch`, or resizes the
   `Term`, and the drain turns the difference into `Cmd::run(fx::pty_write)`,
   `fx::spawn` or `fx::pty_resize`. A new pty comes back as `Spawned`.

Everything that reaches the world lives in `src/app/fx/` (pty, store, os,
ssh, reader) and is named in a `Cmd`: `Cmd::run(fx::save_config, cfg, path)` runs
on the loop after the step. What runs in a tab (`se.proc`, and the host of an
`ssh` typed there, `se.remote`) is
not asked by the view: `Probe` (after output, throttled) runs `fx::probe`, and
`Probed` reports only changes. The environment (`$HOME`, `$SHELL`,
the host name, the start directory, hand.vibe's path, a seed) is read once in
`src/cli/env.cpp` and handed in as `Flags::env` → `m.env`.

The `purity` test enforces it. No clock, environment, file, process, pty,
persistence or randomness call, and no function-local `static`, may appear in
`src/app` or `src/view` outside `src/app/fx/`. No `mutable` model state is
allowed except a memo marked `// memo:` (the snapshot cache, which equals
recomputing it). There is no allowlist: a new need gets an effect.

To add a message: add the leaf to its domain's variant, declare
`update(Model&, Leaf)` in `app.hpp` under that domain, and define it in that
domain's file.

| domain     | handlers in             |
|------------|-------------------------|
| ShellMsg, ClockMsg, the seam | `src/app/session.cpp` |
| TabMsg     | `src/app/tabs.cpp`      |
| PaneMsg    | `src/app/panes.cpp`     |
| TextMsg, SearchMsg | `src/app/clipboard.cpp` |
| ScrollMsg  | `src/app/scroll.cpp`    |
| SelectMsg, PointerMsg | `src/app/pointer.cpp` |
| KeyboardMsg | `src/app/keyboard.cpp` |
| ModeMsg    | `src/app/modes.cpp`; the menus and arrange mode's toolbar in `src/app/menus.cpp` |
| DialogMsg, RequestQuit | `src/app/dialog.cpp` |
| Panel, ToggleSettings | `src/app/settings.cpp` |
| (input: keys) | `src/app/input_keys.cpp` — chords, text, the input method → Msg |
| (input: pointer) | `src/app/input_pointer.cpp` — wheel, press/move/release → Msg |
| (input: widgets) | `src/app/input_widgets.cpp` — resize, focus, gestures on nodes → Msg |
| (subscriptions) | `src/app/subscribe.cpp` — pty readers, blink, clock, frames |
| (effects) | `src/app/fx/*.cpp` — the only code that reaches the world |

### View: composition only

`src/view/*.cpp` turns the model into mayag widget props and composes the
widgets (`tabbed_window`, `tab_strip`, `terminal_view`, `term_dialog`,
`settings_panel`, …). Nothing in hand draws. A
missing visual is added to mayag as a widget, not hand-built in the view.

## Types

`include/hand/core/types.hpp` is the vocabulary:

- **`Strong<Tag, T>`**: a newtype. Explicit in (`SessionId{7}`), explicit out
  (`.get()`), compares and hashes like `T`, and has no arithmetic. It is an
  aggregate so jaal can prove messages carrying it `Sendable`.
- **`SessionId`** routes pty output. **`TabIndex`** is a slot in the strip.
  The two never convert into each other or into an integer silently.
- **`Step`** is `backward` / `forward` (never `-1` / `1`). `wrap(i, step, n)`
  steps i around a ring of n.
- **`Confirm`** is `asking` / `given`. It replaces `bool confirmed`, so a call
  site reads `CloseTab{tab, Confirm::given}`.
- **`overloaded{...}`** turns lambdas into one visitor for `std::visit`.

Messages follow the same rules:
- A choice is an enum: `Where::this_tab`, `HintUse::insert`, `Notice::quiet`.
- An answer is a sum: `Answer::dismiss()` / `Answer::choose(i)`, and the
  "don't ask again" box is its own message (`RememberToggle`).

## Rules

1. **Layering.** Include only downward. A lower layer gets what it needs as a
   parameter. hand → mayag (public headers) → jaal, never around.
2. **No raw concurrency.** Use a task, a stream, or a `CoOwned<Sync T>`. A
   raw primitive needs a grant in `tests/allow_raw_*.txt` with its reason.
3. **One domain per file.** A file holds one domain's handlers (or one
   widget-tree branch, one run mode) and starts with a comment saying what it
   owns.
4. **State is typed data.** Use a sub-model struct per feature and
   `optional` for modes. No `bool` beside the data it guards.
5. **No magic values in messages.** Ids are `Strong`, directions are `Step`,
   choices are enums, and alternatives are variants.
6. **Changes are named.** Input decides; `update` changes. No anonymous model
   edits in the app or view (enforced by `layering`).
7. **Effects are returned.** `update` mutates the model and returns a `Cmd`:
   clipboard, title, window actions, and `Cmd::run` / `Cmd::task` naming a
   body in `src/app/fx/`. It never writes a pty, a file or reads the clock or
   environment (enforced by `purity`). Threads exist only as mayag streams
   and tasks (`Sub::stream`, `Task`).
8. **The UI is mayag.** View code composes widgets with theme tokens. A new
   visual is a mayag widget.
9. **Every behaviour has a check.** `hand --headless` (ctest `app_headless`)
   drives the app like a user. Add an `ok(...)` for every fix. Screens are
   reproducible with `hand --png out.png --shot NAME`.
10. **Zero warnings.** hand builds with `-Wall -Wextra -Wshadow -Wconversion`,
   and a new warning is a bug.

## Run modes (`src/cli/`)

| flag | file | what |
|------|------|------|
| *(none)* | `main.cpp` | the window |
| `--headless` | `cli/selftest.cpp` → `cli/checks/*.cpp` | the self-test, one suite per feature; exit code = failures |
| `--png F --shot NAME` | `cli/shots.cpp` | one staged frame to PNG |
| `--bench`, `--flood CMD` | `cli/shots.cpp` | frame cost, throughput, memory |
| `--repro-narrow[-fish]`, `--repro-resize` | `cli/repro.cpp` | resize repros on real shells |
| `--emit-red`, `--cat-v` | `cli/fixtures.cpp` | hand as a pty test fixture |

The self-test's suites (`src/cli/checks/`) run in a fixed order on one
runtime: `pty`, `caches_exact`, `keystroke`, `settings_panel`,
`every_setting`, `visual_settings`, `terminal_features`, `fish_integration`,
`resize_fish`, `resize_history`, `wide_squeeze`, `wrap_spaces`, `selection`,
`tab_list`, `tabs`, `panes`, `tui_mouse`, `mac`, `theme_editor`,
`config_roundtrip`, `keep`, `keep_robust`, `keep_places`, `ssh`, `ssh_live`,
`clipboard`, `view_true`. Each reports through a `Check`. To add a suite, declare it
in `checks/suites.hpp`, add a file, and list it in `selftest.cpp`.

## Build and test

```sh
cmake --preset dev && cmake --build --preset dev     # build-rel: --preset rel, build-tsan: --preset tsan
cd build && ctest --timeout 120      # the self-test and every wall (ctest -L static: walls only)
```

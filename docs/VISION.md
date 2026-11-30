# hand: a terminal with an agentic editor

**hand is a terminal.** It opens like foot: one window, one shell, no chrome,
instant. Built into it is an editor whose job is to **watch, review and steer
the work of the coding agents you run in the terminal** (Claude Code, Codex,
Aider, Gemini, opencode, …), locally or on any SSH host.

| | Primary surface | Where the AI lives | Example |
|---|---|---|---|
| Editor with a terminal | the editor | a chat panel in the editor | VS Code, Cursor, Zed |
| Agentic terminal | the terminal | AI built into the shell | Warp |
| **Terminal with an agentic editor** | **the terminal** | **in the agents you already run; the editor reviews their work** | **hand** |

hand itself never calls a model, holds an API key or has a chat box. The
agent is any TUI. What hand adds is everything *around* it: knowing what the
agent is doing, seeing what it changed, and fixing or rejecting that change
without leaving the terminal.

## A terminal above all

**One sentence:** hand is a terminal emulator whose tabs can also hold a
file manager and an editor, both of which take their place from a shell.

The shell leads; everything else follows it.

### The parts, defined

| Part | What it is | Its place comes from |
|---|---|---|
| **Terminal tab** | A shell on a pty, local or over ssh. The only thing hand opens on its own. | itself (its `cd`, reported by OSC 7) |
| **File panel** | The sidebar's Files view: a file manager showing one folder of a terminal, as a list that can be opened into a tree. | the terminal it follows |
| **Editor tab** | One file, open for editing, on the machine it lives on. | the terminal it was opened from |
| **Agent tab** | A terminal tab whose foreground program is a coding agent (Claude Code, Codex, …). hand never starts or owns the agent; it notices it. | itself, like any terminal tab |
| **Review tab** | An editor tab showing one terminal's changes against that terminal's baseline, file by file. | the terminal whose changes it shows |
| **Page tab** | Settings, the host book. Not a place on disk. | nothing: the panel ignores it |
| **Sidebar** | The one piece of chrome that is not a tab: Files and Hosts views of the same panel. | the tab in front |

"Where you are" always means **the folder of a terminal**. hand has no other
notion of location: no workspace, no project, no root.

### The rules

1. **hand opens to a shell.** No welcome screen, no file picker, no sidebar
   unless you asked for it (`files.open_at_start`). Close every tab but the
   first and what is left is a plain terminal.
2. **The panel shows the folder of the terminal it follows, and only that.**
   It follows the terminal tab in front; with an editor tab in front, the
   terminal that tab came from.
3. **The panel moves only when its terminal moves.** That means a `cd` in the
   shell, or switching to another terminal tab. It does not move for:
   - switching to an editor tab;
   - opening, saving or closing a file;
   - anything a page tab does.
4. **Each terminal has its own panel state.** Its folder, open folders,
   selection, scroll and back/forward history come back when you return to
   that terminal.
5. **Browsing in the panel never moves the shell.** Going into another folder
   detaches the panel from the shell ("follow" is off). `f` re-attaches it;
   `tab` ("cd here in the shell") moves the shell there instead.
6. **Every editor tab belongs to a terminal.** It is opened from one:
   - a ⌘-click on `path:line` in its output;
   - a row in its panel;
   - ⌘P / ⌘⇧F in its folder.
   `ctrl+\`` toggles between the two. If that terminal closes, the editor tab
   stays open, and the panel keeps what it last showed.
7. **Paths resolve against the terminal.** A relative path in output, in ⌘P
   or in a search is relative to that shell's folder, on that shell's
   machine.
8. **The terminal's machine is everyone's machine.** In an ssh tab, the
   panel lists that host and editor tabs read and save on it. hand never
   mixes a local panel with a remote shell.
9. **State shows where you look.** Open, unsaved and git status appear on
   the file's row in the panel as well as on its tab.
10. **Everything else is a tab.** No modal windows, no floating editors, no
    split workspace layout. Overlays are only for things that last seconds:
    a picker, a question, a toast.
11. **An agent's changes are measured over the git tree holding its
    terminal's folder.** That is the folder the terminal was in when the
    agent started. Outside git, it is that folder alone. This is the only
    place a repo boundary appears in hand, and it is about *what changed*,
    never *where you are*:
    - the panel still shows the terminal's folder, and does not move;
    - ⌘P and ⌘⇧F still search below the terminal's folder;
    - changed files are marked in the panel only where the panel already is.
    The baseline, the review tab and checkpoints all belong to that terminal;
    on an ssh tab they live on its host.

### What it is not

Each line names a real, popular shape that hand deliberately does not take.

- **Not a project-workspace editor** (VS Code, Zed, Cursor, Sublime). Those
  open a folder and hang everything off it: a tree of the root, search in the
  root, terminals docked under the editor. hand has no "open folder", no
  root, no repo-relative tree. A git repo changes nothing about where the
  panel is. (Git still decides *what an agent changed*, rule 11; that never
  touches location.)
- **Not an IDE** (JetBrains, Xcode). No project model, build configuration,
  debugger, test runner or required language server.
- **Not an editor with a terminal inside** (Neovim + `:term`, Emacs vterm).
  In those, the editor is the application and the terminal is a buffer. In
  hand it is the other way round.
- **Not an agentic terminal** (Warp). No AI in the shell, no command blocks
  replacing the prompt, no chat box, no account.
- **Not a multiplexer** (tmux, zellij). No panes inside a tab, no sessions to
  manage. Keeping a remote program alive across a dropped link is tmux's job
  on the server; hand at most reattaches it.
- **Not a dual-pane file manager** (Midnight Commander, ranger as an app).
  The panel is one folder of one shell, not an independent browser you
  navigate the machine with.

### Tests for a new feature

A feature fits hand only if every answer is yes. The first four apply to
everything; the fifth applies to anything about agents.

1. **Is the terminal still the first and last thing you see?** With every
   other tab closed, does hand still look and feel like a plain terminal?
2. **Does its place come from a terminal?** Are its folder and machine those
   of the terminal it serves, never a root or a setting of its own?
3. **Does it leave the panel alone?** Does the panel still move only when a
   terminal moves?
4. **Is it a tab, or gone in seconds?**
5. **Does it work with any agent you could run in a terminal?** With nothing
   installed on the server, and with no model, API key or account in hand
   itself? If it only works with one vendor's agent, it is not a hand feature.

## Who it's for

Developers who live in the terminal and run coding agents, often several at
once and often on remote boxes (dev servers, GPU machines, prod-adjacent
hosts). hand is open source and built to be loved by them, not merely used.

Its edge, in one line: **terminal-native, any agent, local and remote, nothing
to install.** Editors (Zed, Cursor, VS Code) host agents inside an editor;
agent vendors build review into their own tool; multi-agent runners assume
local worktrees. Nobody makes the terminal itself the place where you run,
watch and review every agent on every machine.

## v1 is one demo

> `ssh gpu-box`, start three agents in three tabs. One turns ◆: it needs
> you. Answer it. Another finishes: `⌘⇧D`, walk its diff, revert one hunk,
> select a function and `⌘L` "don't touch this". Back to the shell with
> `Esc`. Thirty seconds, no setup, nothing installed on the box.

Everything that serves this demo ships. Everything else waits.

## What makes developers fall in love

- **It is a great terminal first.** Matches Ghostty/kitty on latency, frame
  times, font rendering, IME and TUI correctness, measured side by side with
  a real `claude` session. Nobody discovers the editor in a terminal that
  feels off.
- **Zero setup.** No account, no server install, no config to get started;
  agent support lights up when an agent runs. One config file (`hand.vibe`)
  and a GUI for every setting.
- **Fast everywhere.** Instant launch, no frame drops under agent redraws,
  remote actions in tens of milliseconds over the shared connection.
- **Honest and safe.** hand never overwrites your unsaved edits, never
  phones home, marks prod hosts in red, and every revert is undoable.
- **Beautiful and quiet.** Restrained, precise UI; nothing on screen that
  isn't earning its place.
- **Hackable.** Small, readable C++ with self-tests and screenshot scenes;
  easy to build, easy to contribute to.

## How hand knows what an agent is doing

Reliable signals first, guesses last:

1. **Agent hooks.** Claude Code `Notification`/`Stop` hooks, Codex `notify`,
   and similar: hand ships a tiny helper (`hand notify …`, which writes an
   OSC sequence to its own tty) and offers to add it to the agent's config.
   Works over SSH because the OSC travels down the same pty.
2. **Terminal signals.** OSC 9 / OSC 777 notifications, BEL, title changes.
3. **Heuristics.** Output flowing = working; quiet at a prompt = needs you.

## Baselines with parallel agents

A baseline belongs to a working tree, not a tab (rule 11). Each agent tab
records the tree holding its terminal's folder (`git rev-parse
--show-toplevel` run there, so worktrees are separate trees).
Two agents in the same tree share one baseline and hand says so on both
tabs, suggesting `git worktree add`. Outside git, the baseline is file
mtimes under the tab's directory.

## The loop

```
 run agent in a tab ──► hand sees it's an agent, takes a baseline
        ▲                         │
        │                 agent writes files ──► changes list fills live
        │                         │
 send feedback (⌘L)  ◄── review: diff per hunk, keep / revert / edit
```

1. **Run.** `claude` in a tab, local or after `ssh box`. hand recognises the
   foreground process as an agent (configurable list) and snapshots the
   working tree as the tab's baseline (git, or file mtimes outside a repo).
2. **Watch.** The tab shows the agent's state: ● working (output flowing),
   ◆ needs you (bell, OSC 9/777, or idle at a prompt), ✓ done. When hand is
   not focused, "needs you" is a system notification. A small count on the
   tab says how many files it changed.
3. **Review.** `⌘⇧D` opens a review tab beside the agent's tab, on the
   tab's machine: the changed files, each as a diff against the baseline.
   `]c`/`[c` walk hunks; keep, revert (writes the file back), or just edit.
   Files you already have open reload as the agent writes them, the touched
   lines glowing briefly; your unsaved edits are never overwritten silently.
4. **Steer.** Select lines (or a hunk) and `⌘L`: hand pastes
   `path:12-30` plus the snippet into the agent's prompt as a bracketed
   paste. ⌘-click any `path:line` the agent prints to open it at that line.
5. **Undo a turn.** Each time the agent goes back to "needs you", hand
   checkpoints the tree (a git stash-style commit object, never touching
   your branch). "Revert last turn" restores it in one step. Agents with
   their own rewind (Claude Code) keep theirs; hand's works for every agent
   and for edits made outside the agent.

`Esc` / `⌘W` always returns to the plain terminal. None of this is visible
until an agent runs or you call it.

## Remote is the same

Every step above works on an SSH host through the shared connection
(`hand::remote`): baseline, diffs and checkpoints are `git` commands over the
ControlMaster, files read and save through the same path as ⌘P. Nothing is
installed on the server. A dropped link reconnects on its own, and an agent
you started inside tmux on the server keeps running there; on reconnect hand
reattaches it (planned, opt-in). hand runs tmux, it never becomes one.

## What hand will not do

- No built-in LLM, chat panel, API keys, AI autocomplete or "explain this".
- No language server, debugger or extension system. The editor is for
  reading diffs and quick fixes, not for living in.
- No agent framework or orchestration DSL. Agents are just programs in tabs.
- No chrome by default. A plain launch must stay as simple and fast as foot.

## Order of work

1. **Terminal bar**: side-by-side with Ghostty on a real `claude` session —
   input latency, frame times, DEC 2026, kitty keyboard (shift+enter), paste,
   IME. Fix every loss before building review features.
2. **Agent awareness**: detect agent tabs; working / needs-you / done state on
   the tab from hooks, OSC 9/777, bell, then heuristics; system notification
   when unfocused; `hand notify` helper. Shots: `agents`. Test: state
   transitions from scripted output.
3. **Baseline and changes list**: per-tree baseline (worktree-aware), live
   changed-file count, shared-tree warning, local and remote. Test: real-ssh
   suite covers remote baseline.
4. **Review tab**: `⌘⇧D` diff editor beside the agent, hunk walk, keep /
   revert, live reload with touched-line glow. Shots: `review`, `review-ssh`.
5. **Steer**: `⌘L` send selection, ⌘-click `path:line`.
6. **Checkpoints**: per-turn snapshots and "revert last turn".
7. **Remote persistence**: optional tmux reattach for agents on servers.
8. **Launch**: README with the demo as a GIF, one-line install (brew, AUR,
   release binaries for macOS / Linux / Windows), contributor guide.

Every step is judged by two questions: does a plain terminal user notice
nothing until they want it, and does an agent user never have to leave hand?

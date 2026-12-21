# Tabs that go nowhere

Status: phase 1 built (Windows-tested; POSIX written, not yet compiled). Owner: hand core.

**Built so far.** `tabs.keep` (default on; off in scripted runs, `HAND_KEEP=1`
turns it on) makes every new tab a keeper tab. The keeper hands the window
the pty itself (THP §2.3 *handoff*: `SCM_RIGHTS` on POSIX, handles
duplicated into the window on Windows) plus a shared-memory output ring
(`core/ring.hpp`). The window reads and writes the pty exactly as before
(`fx/reader.cpp`, unchanged but for a `memcpy` tee into the ring), so a
kept tab costs no extra hop, copy or parse. The window sends a checkpoint
(a toe pack) once output rests for a second, every MB of a flood, and on
quit. Closing the window detaches: the keeper reads the pty again from the
ring's end. Closing a tab ends its program. The next hand asks the keeper
for free tabs at start and opens them in place of a fresh shell, with a
"your tabs are back" toast. Code: `core/keep.cpp` (host), `core/kept.cpp`
(window side), `Pty(PtyAdopt)`.

A tab is a program that keeps running until it ends or you end it. Closing
the window, quitting hand, a crash, an update, or a dropped network does not
end it. A tab running on another computer looks and behaves like a tab on this
one. hand has no other concept for this: there are no sessions, no attach or
detach, and no prefix key.

The user sees only these words:

- **Window**: a view. Closing it ends nothing.
- **Tab**: a program, which may be split into panes.
- **Place**: where a tab runs. This is either *this computer* or a host name
  (`dev`, `pi`). A tab shows its place only when it is not this computer.

## 1. Why not zero's way, and what we keep from it

zero runs toe in its server, runs toe again in each client, and then the
real terminal emulates the same bytes a third time. hand *is* the terminal, so
every byte is parsed **once**, by the window that shows it. The background
process never emulates while a window is watching.

From zero we keep:

- restoring after a reboot as "new shell, same folder";
- `toe::pack` for screens;
- backpressure;
- an in-place upgrade story;
- one size owner per tab.

We drop the named sessions, the 47-message protocol, the second emulator and
the fingerprint that breaks between versions.

## 2. Shape

```
  window(s): hand.exe ──── local link ────┐
                                          ▼
                            keeper (hand keep) ── this computer's ptys
                                          │
                                          └── ssh ── hand keep --stdio ── keeper on dev ── dev's ptys
```

- **keeper**: `hand keep`, the same binary run headless. It owns every pty on
  its computer, plus the ssh links to other computers. It has one thread and
  one event loop (`poll` on POSIX, an IOCP on Windows), with no locks. It has
  no window, renderer, GPU or config UI.
- **window**: today's hand. It never owns a pty. Every tab it shows is a
  stream from its computer's keeper, whether the tab is local or remote.
- **bridge**: `hand keep --stdio`. It is what `ssh dev` runs. It joins ssh's
  stdin and stdout to dev's keeper socket and starts that keeper if needed. It
  is about 50 lines and holds no state.

hand talks to exactly one keeper, the one on its own computer. Remote tabs
are tabs the local keeper relays. When hand restarts, the ssh link stays up,
with no new password and no reconnect.

## 3. The link is THP

The protocol between a window and a keeper, and between keepers over ssh,
is the **Tab Hosting Protocol**, an open standard written so that any host
(tmux, zellij, zero) and any terminal can implement it:
[toe's docs/THP.md](../../external/toe/docs/THP.md). The protocol lives in
**toe**, not hand, because it is pure and shared: any host or terminal
built on toe speaks it from the same header (`toe/thp/thp.hpp`, plus
`toe/thp/inband.hpp` for the tty carrier), and toe's `thp` test holds the
code to the spec. hand is a THP terminal, and
`hand keep` is a THP host at conformance levels 1 to 4. The two speak the
direct transport locally and the in-band transport across `ssh` with no
setup. hand's own parts are what touch the OS: the local transport
(`core/ipc*.cpp`) and the keeper (`core/keep.cpp`). In the types, each message is a type, each
direction a closed variant, and the codec is derived from each message's
field list.

## 4. One emulator: ring, offset, checkpoint

Each tab's output is a byte stream numbered from 0. The keeper keeps:

- a **ring** of the newest output, `[r0, w)`, 8 MB by default and growing
  lazily;
- a **checkpoint**: a toe pack of the screen and history at offset `c`, with
  `r0 ≤ c`. While no checkpoint has been sent, `c = 0` and the pack is an empty
  screen.

**Attach** (`have` = what the window already holds):

- `r0 ≤ have ≤ w`: the keeper streams `out[have, w)`. This is a reconnect,
  with nothing redrawn and no flicker.
- otherwise: the keeper sends `snapshot(c)` and then `out[c, w)`. This is a
  fresh window or a hand restart.

**Checkpoints** come from the window, which already holds the parsed screen.
It sends `keep` when the stream since `c` passes a quarter of the ring, on
idle (2 s after output stops), on `detach` and on quit. They are cheap
because they are **incremental**:

- History rows are packed once each as they scroll off (`toe::pack_row`).
- A checkpoint carries only the rows that are new since the last one, plus the
  screen and tail (`pack_end`), so its cost is about one screen.
- The keeper concatenates the rows into the pack it will serve.
- After a resize or reflow, the window sends `full = 1` with a whole pack.

**Who parses, and when:**

| situation | keeper does |
|---|---|
| a local window is attached | never parses. When the ring is full it **stops reading** the pty, so the shell blocks exactly as it does in a terminal today. This is the throttle. |
| no window is attached | drains the pty always, so a build in a tab nobody watches never stalls. When the ring is full, it feeds the oldest bytes into its own toe model and moves `c` forward. A checkpoint from a window replaces that model and frees the memory. |
| a remote window is behind (slow link) | **skips ahead** (mosh-style): it parses, then sends a `snapshot` instead of megabytes the window would only scroll past. The remote shell is never blocked by the network. |

The result is that a byte is parsed once while you watch it, and once more
only for tabs nobody is watching. The keeper's model exists only while it is
needed.

**After a hand crash** the keeper notices that the link dropped without a
`bye`, relaunches hand, and hand attaches every tab. It gets `snapshot(c)`
plus the ring, which recreates the screen exactly.

## 5. Lifetime and disk

- **Start:** hand connects to the keeper socket. If nothing answers, it
  starts `hand keep` fully detached:
  - POSIX: double fork plus `setsid`.
  - Windows: `DETACHED_PROCESS | CREATE_BREAKAWAY_FROM_JOB |
    CREATE_NEW_PROCESS_GROUP`.

  A lock file ensures one keeper per user per computer. The keeper is up in
  under 10 ms.
- **Exit:** the keeper exits 10 s after it has no tabs and no windows.
- **Disk:** the keeper writes `state` (owner-only) into its directory:
  - Windows: `%LOCALAPPDATA%\hand\keep\`
  - Linux: `$XDG_STATE_HOME/hand/keep/`
  - macOS: `~/Library/Application Support/hand/keep/`

  It saves the layout, each tab's place, cwd, title and last command, and the
  checkpoints, appended as they arrive and compacted in the background.
- **Reboot:** the programs are gone and the screens are not. Each tab comes
  back with its output, ending in a dim line `— restarted · same folder —`
  and a fresh shell in the same cwd. If a command was running (from the OSC
  133 log), a chip offers `↻ npm run dev`.
- **Upgrades:**
  - *hand* upgrades freely: the new window attaches to the same keeper.
  - *keeper* upgrades are rare, because the keeper is small and its protocol
    is additive. A new hand that finds an older keeper keeps using it. The
    new keeper takes over when the old one has no tabs left, or (POSIX) by
    `exec` with the pty fds kept open.

## 6. Security

- The socket is local and owner-only:
  - POSIX: a `0700` directory, plus a `SO_PEERCRED` / `getpeereid` uid check.
  - Windows: a named pipe with an owner-only DACL and
    `PIPE_REJECT_REMOTE_CLIENTS`.
- No network listener exists. Remote access is ssh only, so ssh's
  authentication, keys and audit trail apply.
- The keeper runs only what a link asks for, and a link reaches it only as
  the same user.

## 7. Remote tabs: the experience

### 7.1 Finding them

There are four ways in, and all of them end the same way: the remote tabs
appear right after the current tab, in the remote host's colour.

1. **Just ssh.** You type `ssh dev` in any tab. When dev's shell starts, its
   THP hook asks the terminal (`ESC _ thp ? 1 ESC \`, THP §4.2). The tab then
   shows a chip: **dev has 3 tabs · Open**. Clicking it, or pressing the
   chord the chip shows, opens them. "Always for dev" remembers the choice.
2. **Type `hand` on dev.** It finds no display, notices it is running inside
   hand (XTVERSION), and asks your hand to open dev's tabs. The ssh tab stays
   as it was.
3. **New tab on…** Right-click `+` or use the strip menu: *This computer ·
   dev · pi · Connect to…*. The hosts come from `~/.ssh/config` plus the
   recent ones. `ctrl+shift+t` opens the new tab in the **same place** as the
   current one.
4. **`hand dev`** from any shell opens a window on dev's tabs.

### 7.2 Looking local

- A remote tab has the same strip, drag, split, arrange, menus, search,
  selection, links and images as a local one. Every byte is parsed locally,
  so scrolling and selection never wait on the network.
- The tab carries a small `dev` chip. The host's colour is a hue hashed from
  its name, and it also tints the pane border in arrange mode.
- Local and remote panes may share a split.
- Right-click a tab and choose *Open a new tab here* to open on the same
  host.

### 7.3 Signing in

- The keeper runs `ssh dev hand keep --stdio` in a pty. While ssh asks for a
  password, an OTP or a host-key "yes", hand shows that pty in a small sheet
  over the tab area. You answer it exactly as you would answer ssh, and the
  sheet closes when the link comes up.
- With an agent or keys the sheet never appears.
- On POSIX the keeper adds `-o ControlMaster=auto -o ControlPersist=10m`, so
  new links reuse the same connection.

### 7.4 Losing the network, and getting everything back

- Remote tabs stay on screen with their contents.
- A thin bar shows **dev · reconnecting in 3 s · Retry now**.
- Keys typed meanwhile are **not** sent later, because a delayed `rm` is worse
  than a lost one. A flash says *offline, not sent*.
- On reconnect, `attach(have)` resumes from the exact byte with no redraw.
- After the laptop sleeps, the reconnect starts the moment the OS says the
  network is back.

**The connection is kept, not only the tabs.** Coming back must restore
everything that made the remote tabs work, exactly as it was:

- **The route.** A place remembers its **recipe**: the exact `ssh`
  arguments that reached it. That is either what you typed in a tab (read
  from the ssh process's argv) or what *New tab on…* ran. A reconnect runs
  `ssh <your options> -T <dest> hand keep --stdio`, so ProxyJump,
  ProxyCommand, bastions, `-i`, `-p`, `-o` and everything in
  `~/.ssh/config` apply just as they did. hand never parses ssh's config;
  ssh does. hand adds only `ServerAliveInterval=5`, `ServerAliveCountMax=3`
  (a dead link is noticed within 15 s) and `ClearAllForwardings=yes`.
  Forwards are not ssh's job any more (next point).
- **The forwards.** `-L`, `-R` and `-D` from the recipe become THP
  channels (THP §13), held by the local keeper:
  - Your `localhost:8080` and your SOCKS port keep listening through drops,
    reconnects and hand restarts.
  - If your own interactive `ssh` still holds the port, the keeper waits
    and takes the port over the moment that ssh exits.
  - Connections that were open end when the network drops, as TCP
    connections must. The next connection works as soon as the link is
    back.
- **The agent.** dev's keeper gives every tab one `SSH_AUTH_SOCK` that
  never changes, and joins each use to the agent on your machine through
  the current link. `git push` in a shell that was started three
  reconnects ago just works.
- **Ports you didn't forward.** dev reports the ports its programs listen
  on (THP `ports`). A chip offers **dev:3000 · Open here** and forwards
  it, so `localhost:3000` is the same on both machines.
- **Everything that is already VT** travels inside the output, so it works
  remotely with no extra work: the clipboard (OSC 52), links (OSC 8), the
  cwd for *new tab here* (OSC 7), notifications (OSC 9/99/777), progress,
  command marks (OSC 133), and kitty and sixel images.
- **Passwords and 2FA** on a reconnect appear in the same small sheet
  (§7.3). With an agent or keys, the reconnect is silent.

### 7.5 Two computers on one tab

The tab has one size. The window you last typed in sets it. Other windows
show the tab cropped, with a chip **sized for laptop · Fit here**.

### 7.6 Ending things

- Closing a remote tab ends the program on dev.
- Closing the window, or quitting hand, leaves dev's tabs running on dev. The
  next time hand opens, it reconnects to them.
- *Disconnect dev* (on the strip menu) closes dev's tabs **here** and leaves
  them running there.

### 7.7 dev has no hand

The chip says **dev has no hand · Install**. hand checks dev's OS and CPU
(`uname -sm`), downloads the matching release from GitHub, and copies it to
`~/.local/bin/hand`. Before anything runs, it shows you the exact command.

### 7.8 Versions

The link is additive (§3), so mixed versions work with what both sides have.
If a peer is older than the minimum, the chip says **dev runs hand 0.5 ·
Update**, which reuses the install path.

## 8. The experience on this computer

| moment | what you see |
|---|---|
| close the window | it closes and the tabs keep running. The first time only, a tip on the next start says *5 tabs kept running while hand was closed*. |
| open hand | the same windows, tabs, splits and scroll positions. A tab that printed while you were away has its activity dot. |
| quit (`ctrl+shift+q`, ⌘Q, strip menu) | **Quit hand · ends 5 tabs**. It asks only if a program other than an idle shell is running (the existing confirm). |
| hand crashes | the window comes back by itself with *hand restarted · nothing lost*. |
| update | the next start uses the new hand, and the tabs are untouched. |
| reboot | see §5. |

Nothing appears in the tray. The keeper never names itself in the UI. About
shows "*5 tabs running in the background*" for the curious.

## 9. Cross-platform

| | Windows 10 1809+ | Linux | macOS |
|---|---|---|---|
| pty | ConPTY (bundled OpenConsole), owned by the keeper | `forkpty` | `forkpty` |
| keeper socket | `\\.\pipe\hand-keep-<user SID>` | `$XDG_RUNTIME_DIR/hand/keep.sock` | `$TMPDIR/hand-<uid>/keep.sock` |
| event loop | IOCP (`GetQueuedCompletionStatusEx`) | `poll` | `poll` |
| detach | `DETACHED_PROCESS`, job breakaway | double fork, `setsid` | double fork, `setsid` |
| ssh | inbox OpenSSH (`ssh.exe`) | system ssh | system ssh |
| hand-crash relaunch | `CreateProcess` | `posix_spawn` | `posix_spawn` |

Mixed links work, such as a Windows hand on a Linux host, because the
protocol and toe packs do not depend on the OS.

## 10. Budgets

- Keystroke to echo, local: at most 50 µs on top of today (one local socket
  hop each way).
- Throughput, local: at least 90 % of today's `cat` speed. Parsing costs
  ~4 ns/byte and a socket copy ~0.1 ns/byte.
- Reattach after a hand restart: 20 tabs with 10k lines each in under 50 ms,
  because a pack unpacks without parsing.
- Keeper memory: the ring, plus the checkpoint, plus a toe model only while
  no one watches.

## 11. Phases

1. **Local keeper.** `hand keep`, the link codec, ring, attach, and
   checkpoints. hand's tabs become streams, closing a window keeps them, and a
   hand restart restores them. This works on all three OSes.
2. **Disk.** State file and reboot restore.
3. **Remote.** Bridge, `place` and `prompt`, the host chip, *New tab on…*,
   OSC discovery, reconnect and skip-ahead.
4. **Many windows** in one hand, and moving tabs between them.
5. **Install and update** a remote hand.

Each phase ships on its own. A setting, `tabs.keep` (on by default), keeps
the old in-process ptys for anyone who wants them, and the headless suite
runs both ways.

## 12. Tests

- Codec: round trip plus a fuzz pass in the headless suite.
- Keeper in-process (a loopback link) under `--headless`:
  - attach, then detach, then reattach gives byte-exact screens;
  - ring overflow with no window gives the same screen as direct parsing;
  - `have` resume sends no snapshot;
  - kill-and-relaunch recovers the screen.
- Real processes (`ctest keep_*`): start a keeper, run `printf` in a tab,
  kill hand, start hand, and compare screens.
- Remote: a loopback "host" (`ssh` replaced by `hand keep --stdio` directly)
  runs the same tests over the stdio path.

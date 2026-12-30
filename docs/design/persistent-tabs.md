# Tabs that go nowhere

Status: phase 1 built and tested on Linux and Windows; the keeper is hardened
and upgrades in place (§10); it relays other computers' tabs over ssh
(§14, POSIX; the window UI for it is next). Owner: hand core.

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

## 0. What multiplexers get wrong, and what hand does instead

The problem is the one tmux, screen and zellij solve badly: work that must
outlive the window, the laptop lid and the network. Each row is checked by a
test, not claimed.

| tmux & co. | hand | checked by |
|---|---|---|
| You must remember to start it *before* the long job | every tab is kept, always (`tabs.keep`) | keep suite |
| A second terminal emulator between the program and you: every byte parsed twice, a keystroke takes a hop | the window reads the keeper's pty itself (handoff); one parser; a key is a `write` | keep suite ("no hop") |
| Attach redraws *its* idea of the screen: pictures, command marks, a program's colours, keyboard protocol, tab stops are gone | the tab comes back as it was -- replayed byte for byte, or as a pack / vt snapshot that carries all of it | toe `reattach_test` (table: every feature kept, every way); keep suite "keeps what multiplexers drop" |
| Scrollback in a copy mode, mouse and selection fight the outer terminal | the window's own scrollback, selection and search | -- |
| A prefix key in front of everything; nesting tmux in ssh in tmux | no prefix, no nesting: a tab kept on dev is a tab | -- |
| One size for all clients: the smallest wins | the window you last typed in sets it (§7.5) | -- |
| Two clients on a session fight silently | one window shows a tab; the other is told and offered **take back** | keep_places, live |
| `ssh dev` then `tmux attach` -- by hand, every time | connecting to dev takes back its kept tabs; a lost link comes back by itself, the tab says so | live suite |
| A password or OTP host: every reconnect is a dead pane until you retype it into the right one | ssh's question comes to the window as a sheet (password, passphrase, code, new host key); answer once, in any window | ssh checks, keep_places |
| A job that finishes while detached tells nobody | the keeper notifies the desktop | keep suite |
| Panes and windows are the multiplexer's; your terminal's own tabs and splits are lost on restart | the window's tabs and splits are kept by the keeper (THP `layout`, once a second when they change) and come back as they were -- order, names, 30/70 splits, the focused pane | keep suite "as it had them" |
| Closing a pane is final | 8 s undo; **put away** keeps it running off-screen | keep suite |
| A reboot loses every session (tmux-resurrect brings back folders and at most the visible text) | every tab comes back after a reboot: its whole screen and history, a note, and a fresh shell in the folder it was in; the window's layout with it; tabs on other machines come back *running* (THP §6.1, §11) | keep "keep/disk", keep_places "restarts with disks" |
| A link that hangs without breaking (laptop asleep, NAT forgot it) looks alive for minutes | the keeper pings its places end to end and calls a link dead after 15 s of silence, then reconnects; the round trip is known (THP §7.1). The keeper there does the same with its end, so the tabs are free when the link is made again | keep_places "round trip", "died without a word" |
| A tab closed as the link died comes back with it | the close is kept, on disk too, and said again until the far keeper lists the tab no more | keep_places "while the link was dying", "restarted in between" |
| Keys typed as the link died: lost silently, or typed late | the far keeper says how much input it took (THP `took`); keys just typed are sent again, older ones are never typed late and the window says how many did not arrive | keep "THP took" |
| A password prompt over ssh looks like any other text | the keeper reads the tty's modes and says when input is secret (THP `mode`) | keep "mode" |

Fast, measured (Release, toe `reattach_test`): a busy tab -- 10k lines of
history, 50 commands, a 1024x1024 picture -- packs in 9 ms and unpacks in
9 ms (6 MB); as a vt snapshot, 12 + 10 ms. A 4 MB kitty picture sent in
icat's 4 KB chunks parses in 9 ms (it was 132 ms: the upload buffer was
reallocated per chunk). A key echo on a LAN host: 1-3 ms.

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
`hand keep` is a THP host at conformance levels 1 to 5 (5: `ping`, `took`,
`restore`). The two speak the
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
- **Disk** (THP §6.1, `core/keep_disk.*`): this user's keeper keeps its
  tabs in an owner-only folder that outlives a reboot:
  - Windows: `%LOCALAPPDATA%\hand\keep\`
  - Linux: `$XDG_STATE_HOME/hand/keep/`
  - macOS: `~/Library/Application Support/hand/keep/`

  An `index` (the tabs in order, the windows' layouts, the places and how
  they were reached) and a file per tab (its checkpoint pack, the output
  after it, size, title, the folder its program is in *now*, what started
  it). Each write is a new file, fsync'd, renamed over the old: a power cut
  leaves the last whole state. Each file ends in its length and a checksum
  (FNV-1a 64): one cut short or damaged is read as no file, never as a
  shorter state; files written before that (format 1) are read as they are.
  A tab that opened, moved or was renamed is written within 2 s; one that
  only prints, every 30 s; everything on `SIGTERM` (logout, shutdown).
  `HAND_KEEP_DISK=<folder>` moves it, `=0` turns it off; keepers at other
  addresses (tests) keep nothing.
- **Reboot:** the programs are gone and the screens are not. The next keeper
  lists each tab `restored`, same id; a window attaching one starts it
  again: its screen and history as they were, the old program's modes let
  go (mouse, keyboard; the alternate screen if it was on it), a dim line
  `── restarted <when>: the program before this ended with the computer`
  below where its cursor was, and a fresh shell in
  the folder it was in -- the tab's own shell or `ssh` login if that is what
  it ran, never another command. Ending a restored tab discards it; one
  nobody opens for a month is dropped.
- **Reboot of this machine, tabs on another:** the relay's places and each
  relayed tab's upstream offset are on disk too. After the reboot the tabs
  are listed at once (screen from disk), the places are reached again, and
  each tab resumes by offset: what dev printed meanwhile arrives, nothing is
  redrawn if dev still holds it.
- **Reboot of the other machine:** dev's keeper restores its tabs; the relay
  sees dev's new `instance`, keeps the tabs dev lists `restored` and
  attaches them afresh. Here the tab simply goes on: its old screen, the
  note, a new shell at dev. Tabs dev did not restore end, as before.
- **Upgrades:**
  - *hand* upgrades freely: the new window attaches to the same keeper.
  - *keeper* upgrades are rare, because the keeper is small and its protocol
    is additive. A new hand that finds an older keeper keeps using it. The
    new keeper takes over when the old one has no tabs left, or (POSIX) by
    `exec` with the pty fds kept open.
  - A keeper from before places (§14) that cannot `exec` either keeps its
    tabs; tabs on other machines go to a newer keeper beside it
    (`keep-next.sock`, `kept::places_address`), and a new window lists
    both, so they come back like any other.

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

*Built (1, simpler):* a plain `ssh dev` typed in a local tab is seen by the
foreground probe; once a run per host, a word says **ssh dev lives in this
tab only** with **keep on dev**, which opens a tab kept there (taking back a
kept tab dev already has). The pane menu has *New tab kept on dev* for such
a tab any time. Hosts with their own command or tunnels, or known not to
have hand, are not offered. Built: ssh.cpp check "typed in a plain tab".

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

- The keeper runs `ssh -T dev -- sh -lc 'exec hand keep --stdio'` with no
  tty and `SSH_ASKPASS=hand`, `SSH_ASKPASS_REQUIRE=force`. ssh asks every
  question (a password, a passphrase, an OTP, a host key's "yes") through
  askpass. hand-as-askpass asks the keeper; the keeper asks every window
  that listens (`prompt`), and the first answer wins: the others put the
  question away. With an agent or keys nothing is asked. An answer counts
  though the helper that brought it has left: it waits a second for the
  keeper's hello, and a keeper busier than that used to read the hello,
  find the socket closed and let the answer go (0.6.7).
- Why askpass and not a pty: a pty would make hand parse ssh's prompts out
  of a byte stream; askpass hands over each question whole, with its kind
  (`SSH_ASKPASS_PROMPT`), as ssh itself intends.
- When ssh fails, its last line on stderr ("Permission denied
  (publickey)") is the place's `detail`: the user sees ssh's own words.
- `ControlMaster` is left to the user's ssh config: forcing it would share a
  socket the user did not ask for.

*Built:* the window is one of those that listen. Its places watch lists
`x-hand-prompt`, so every open question comes as a sheet over the window
(the dialog's look, a key badge): **Sign in to dev** with ssh's own words
and a field that draws a dot per character, never the text; **Unlock your
key for dev** for a passphrase; **dev wants a code** for an OTP; **First
time on dev** with the fingerprint for a new host key (enter trusts it).
The sheet has the keyboard (the window's chords pass; a paste goes in, one
line), enter sends, esc cancels (ssh hears no), and what was typed is wiped
once sent. Answered in another window or at `hand keep --reach`, it goes
here too. A tab opened on a host (`ssh.keep_there`) no longer uses
BatchMode: the watch runs while the tab is being reached, and the reach
waits as long as a question is open (up to 5 minutes), so a password host
is kept there like any other, and its reconnects ask the same way. Checks:
ssh.cpp "a sheet over the window takes the keys", keep_places "the
window's reach waits while it is open".

### 7.4 Losing the network, and getting everything back

- Remote tabs stay on screen with their contents.
- A thin bar shows **dev · reconnecting in 3 s · Retry now**.
- Keys typed meanwhile are **not** sent later, because a delayed `rm` is worse
  than a lost one. A flash says *offline, not sent*.
- On reconnect, `attach(have)` resumes from the exact byte with no redraw.
- After the laptop sleeps, the reconnect starts the moment the OS says the
  network is back.

*Built:* a window follows its keepers' `places` news (`kept::watch_places`,
its own link, while it has a tab kept elsewhere or the hosts page is open).
A tab whose place is down shows a card -- **lost dev · reconnecting in 4s ·
why** and **this tab is still running there · nothing is lost** -- with one
button, **try now** (enter; a `reach` with no recipe). Keys and pastes are
held back while it is down (a paste says *not pasted*); a drop on a tab not
in front, and the return, are said in the corner. Measured on a LAN: the
link's ssh killed, the card up at once, back by itself in ~1.4 s.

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
  (§7.3). With an agent or keys, the reconnect is silent -- and with a
  password or a key's passphrase too, after the first time: the keeper
  keeps what let ssh in, per place and per question, in its memory only
  (never on disk, not in an upgrade's state; wiped when the place is left
  or the keeper goes), and gives it to the next run of that place's
  command. It is proven by the link coming up. Asked twice in one run, or a
  run that ends in "Permission denied", and it is forgotten and the sheet
  asks. A one-time code is never kept. `HAND_KEEP_REMEMBER=0`: nothing is.
- **A window for a machine.** `hand --tabs-of dev` (the tabs page's
  "all in a new window", ctrl+enter) opens with every tab that runs on
  dev in place of a shell of its own: it waits for the keeper's word on
  dev (linking it first if need be, ssh's questions in that window), asks
  the windows that show its tabs, and falls back to a shell with a word
  why if none came.
- **One machine, two names** (an alias and its address): the same keeper
  answers both links (its hello's instance), so the second says `same`
  and the tabs page lists the machine once.
- **A look, not a take** (`x-hand-peek`). The tabs page shows the selected
  tab's screen beside the list, live, before anything is asked for. A tab
  of this window is drawn from its own screen. Any other is asked of the
  keeper that holds it: `peek{req, tab, have, wait}` is answered by
  `peeked{req, tab, state, at, cols, rows, why, data}` -- the screen alone
  (no history) as a toe pack, a few hundred bytes to a few KB. Nothing is
  attached, resized or taken, and the window that shows the tab is never
  asked. The keeper keeps a history-less model per previewed tab (at most
  8, dropped 5 s after the last look) and feeds it from the ring, so a
  look costs what printed since the last one. With `wait`, a look whose
  screen is still as the asker has it (`have`) is held until it changes
  (at most 2 s, then `same`): the watcher asks once per change, at most
  ~30 a second, and not at all while the tab is still. A tab at a place
  is asked of its place through the relay and the answer passed back --
  one look per tab at its place for every asker here (the place knows
  this keeper as one link, whose next look at a tab replaces the one it
  held): askers of the same moment share it, one that would not wait is
  told `same` here while it is held, and one that has another moment has
  the screen asked from scratch for all of them.
  Bounds: one pending look per asker and tab (asked again, the pending
  one is the new one's), 16 held per keeper and 16 on their way per
  place, each given up after 5 s, 1 MiB per answer, and an answer to a
  look never asked is dropped. A keeper too old to answer is not asked:
  the window hears why at once and shows the tab's facts without a screen.
- **What every tab shows, on its row.** While the page is in front the
  window glances at every listed tab once a second (`kept::watch_glances`:
  the same `peek`, without `wait`, one tab at a time). A tab that stayed
  as it was answers `same` in a few bytes -- whether or not the keeper
  still keeps a preview of it -- so a page of still tabs costs a round of
  tiny answers; one that printed sends its screen, which the window turns
  into text off its own thread. The row says the last line that says
  something (a bare prompt gives way to the line above; a program that
  owns the whole screen says none) and marks a tab that is printing. What
  is typed on the page matches names, folders and machines, and then the
  words on those screens: a tab is found by what it shows.
- **Managed from the list** (`TabsAct`). No new wire: every act is one the
  protocol already has, sent on a short link of its own.
  *End* is THP `end` to the tab's keeper (`kept::end_tab`, `hand keep --end
  ID`): a tab at a place is ended there by the relay, a pane of this window
  closes as its own close would. It is asked twice -- the first `del` arms
  it (the row says so, three seconds, `esc` or moving on takes it back) --
  and a row asked to end says *ending...* until its keeper lists it no more.
  *To the background* is the window's put-away. *A window of its own* is
  `hand --tab ADDRESS#ID ...`: the new window waits for those tabs to be
  listed (4 s at most), then has each as `enter` on its row would -- a
  window that shows one is asked, and lets go. Rows are marked by what
  they are (a pane's session, or keeper and id), so marks hold while the
  list re-sorts; what is done is done to the marked rows in view.

### 7.5 Two computers on one tab

*Live at both places (`tabs.mirror`, on).* One window has a tab; every
other window that had it follows it: a pane whose tab is shown elsewhere
watches it through the keeper (the tabs page's `peek`, held until the
screen changes -- nothing attached, the window that has it never asked)
and draws that screen in place of its own still, cut to the pane around
the cursor, with one line at its foot: **● live · open on laptop · 212×58
there · take back ⏎**. Only the front tab's panes are followed. Off: the
still and the card. *The tab follows the keyboard (`tabs.type_takes`,
on).* Text typed into such a pane asks for the tab and goes to its
program once it is here (a refusal drops it, and says why); `enter` asks
without typing. Off: only `enter`, and nothing typed reaches a tab
someone else has. A take refused on another machine says why here: the
relay keeps that keeper's words on the place (`PlaceInfo::refused`,
`refused_tab`, counted in `refusals`), and the window says each once --
**build stays on dev · the window that has it did not let go**.

The tab has one size. The window you last typed in sets it. Other windows
show the tab cropped, with a chip **sized for laptop · Fit here**.

*Built:* one window shows a tab at a time, and the keeper tells the one
that lost it (`error` code 5, *taken by another window*). A keeper
relaying a place shows only the tabs that are its own there -- opened
through it, or asked for by a window here (`Relay::want`) -- and lists the
rest; a tab another machine's window shows is listed **shown** here, so
opening a tab on dev does not pull the desktop's tabs over unasked. A key
typed here into a tab the other machine took takes it back (the window you
last typed in), key included. Before this, two machines' keepers on one
host took each other's tabs on sight: output went to whichever attached
last, and the other's keys were dropped.

The window that lost a tab says so: its keeper lists the tab in `places`
(`PlaceInfo::elsewhere`), and the tab shows a calm card, **dev · open on
another computer · still running on dev · nothing is lost · take back ⏎**,
its second line says *open on another computer*, and a tab not in front
gets a word in the corner. Keys and pastes are held back meanwhile (nothing
typed lands in a shell someone else is looking at); enter, the card or the
menu sends `take` (x-hand-place 0x86), the keeper asks for the tab again
(`Relay::want`), and the other machine's window gets the same card.

**Tabs you left open come with you.** You walk away from the desktop with
hand open, and connect to it from the laptop: its tabs are in a window
there, not free, so nothing came over. Now they do, when asked for:

- The laptop's keeper lists them by name (`PlaceInfo::open`: title,
  program, folder), and on connecting the window says so once: **3 tabs are
  open on desk · xibe, nvim, train · ctrl+shift+r brings them here**, with
  **bring here** on the toast. Afterwards the right-click menu has them
  under **OPEN ON desk**, one by one or all.
- Bringing one is an attach the user asked for: `take` (x-hand-place 0x86)
  ahead of it marks it so, and the desk's keeper, instead of refusing a tab
  its window holds (§2.3: a handed pty has one reader), asks that window
  with `yield` (0x87, to links listing `x-hand-yield`). The window sends its
  screen to the keeper, lets go of the pty, and keeps the pane with the
  same calm card: **this tab is open on another computer · still running
  here · nothing is lost · take back ⏎**.
- A window that does not let go within 3 s (asleep, an older hand) keeps
  its tab: the attach is refused as before, the laptop's pane shows the
  card, and enter asks again. Nothing is ever taken from a window by force.
- Back at the desk, enter in one takes it back, and a word offers the rest
  in one go (**2 more tabs are on another computer · ctrl+shift+r takes
  them back too**). The laptop's window gets the card. A tab that ended
  over there closes here as if it had ended here.
- A desk window opened *after* its tabs went (hand restarted there) has no
  pane to put a card on. Its keeper says which of its tabs only another
  computer shows (`lent`, 0x88), and the window offers them once: **2 tabs
  of this computer are open on another one · ctrl+shift+r takes them
  back**; the menu keeps them under **ON ANOTHER COMPUTER**.
- A window's spare shell (started ahead for the next tab) is nobody's tab
  yet and is not listed.
- **One list per machine.** The hosts page shows, under **TABS RUNNING
  THERE**, every tab of the selected host this window knows: its own (**go
  to**), the ones put away (**bring back**), the ones a window there shows
  and the ones a third computer follows (**bring here**), and **bring all N
  here** beside the heading (ctrl+shift+r on the page). ctrl+shift+r with
  nothing closed or put away brings what is elsewhere: this computer's tabs
  first, then the ones open at a place.
- **Coming home needs no asking.** The other computer lets go without a
  word when it sleeps or its window closes: the keeper stops naming the tab
  in `lent`, and the pane's card turns to **the other computer let go of
  this tab · any key carries on here**. It carries on by itself when the
  window gets the focus or the tab comes to the front (`come_home`); a
  window nobody is at takes nothing, so two computers never pull at a tab.

**The hand-off on the wire** (`x-hand-yield`, on top of THP; every field
below is appended under THP's evolution rules, so either side may be older):

| frame | dir | body | |
|---|---|---|---|
| `take` 0x86 | T→H | `tab:u64` | the user asked for this tab: the next `attach` of it on this link may ask a window for it |
| `yield` 0x87 | H→T | `tab:u64` `by:str` | to links listing `x-hand-yield`: let go of it; `by` is the asking computer's name |
| `lent` 0x88 | H→T | `list<OpenTab>` | the host's tabs only another computer shows, on every change |

`OpenTab := tab:u64 title:str cwd:str program:str by:str` (a `rec`).

- **Names.** A relay's `hello.place` is its computer's own name. The host
  keeps it per link, so `yield.by` says who asks and `OpenTab.by` who shows
  a tab: the card reads **this tab is open on laptop**, not "on another
  computer". A relay lists `x-hand-lent` and is sent `lent` too: a tab the
  host lists as shown that is *not* in it is in a window of the host's own
  (**desk · open in a window there**); one in it is on a third computer,
  named.
- **Only a window that can let go is asked.** A window's tab link lists
  `x-hand-held`. A take of a tab held by a link without it (an older hand's
  window under a newer keeper) is refused at once with `error` 3 and the
  reason, instead of after the 3 s wait.
- **No ask is lost to a race.** The window hears `yield` on a link of its
  own, opened when its first tab is; one that says `hello` while an attach
  waits is sent the pending asks.
- **One round trip to ask, one to answer.** `take` and `attach` go together;
  the window's detach serves the waiting attach at once (no poll), and the
  refusal has its own deadline in the host's wait.
- **Whole screens cross compressed.** A tab brought over arrives as its
  screen and history: megabytes of text. hand reaches a place with ssh's
  `Compression=yes` unless `~/.ssh/config` sets it (measured on kept tabs:
  0.8-6.3 MB pack to 76-350 KB; 100 MB of build output over a 100 Mbit LAN
  took 5.5 s compressed, 8.6 s not), so a tab comes in a tenth of the time
  on a slow link and keys are no later.
- **What a link can do follows the binaries, not its age.** Both keepers
  upgrade in place and their link outlives both binaries, so a `hello` read
  once goes stale: each side would go on treating the other as the hand it
  first greeted (a place's open tabs counted, never listed). A keeper says
  `hello` again on every link after an upgrade in place; a host answers a
  repeated `hello` as it answers the first (its caps, its listing), and a
  relay that hears one naming a new `x-hand-gen` says its own once more --
  the answer names the same generation and is not answered, so it ends.
  Older ends ignore a second `hello`, which is what they did before.
- **Who asks.** `yield.by` is the asking computer's name; empty, a window
  of the host's own (its link lists `handoff`: a pty is handed to no other
  machine); `another computer` for a keeper elsewhere that names none. A
  tab asked for by a window of the same computer has **moved**: the window
  that let go closes its pane (its last tab stays, with a card). One asked
  for from elsewhere is **lent**: the pane stays as a still, to come back to.
- **A refusal says why.** `error` 3's text is for the person who asked: the
  window that has it runs an older hand (restart that window), or it did
  not let go in time (busy, asleep). A pane made only to bring the tab goes
  with the refusal; the words are shown where you are.
- **One listing, every tab.** A window's watch on its keepers is sent their
  `tabs` on every change, the relayed ones with their place: with `places`
  and `lent` that is every tab that runs and where each is shown, which is
  the tabs page (ctrl+shift+l) -- the same facts from either computer.
- **A tab is listed by its name.** A tab handed to a window is read by that
  window alone, so the keeper never sees the title its program sets. The
  window says it (`named`, to a keeper that lists `x-hand-title`); the keeper
  lists the tab by it at its next probe (a title that spins costs one
  listing a second), and passes it to the tab's place if the tab is kept on
  another machine. Without it the listing falls back to program and folder.

*Built:* `kept::watch_wanted` (a window's ear at each keeper it has tabs
in), `TabWanted`/`TabGone`/`BringOpen`/`TakeBack`/`LentNews`/`TakeHome` (src/app/ssh.cpp), the
keeper's `Waiting` attaches (src/core/keep.cpp); checked in the keep suite
(both sides through the app) and keep_places (asked, refused in time,
let go, taken back).

### 7.6 Ending things

- Closing a remote tab ends the program on dev -- after a moment: a closed
  tab (any shell, here or there) is held for 8 s, still running, its screen
  still filling, with **undo** on the toast and ctrl+shift+r. Undo puts it
  back exactly as it was. Quitting ends what is held; a tab whose program
  exits by itself is not held.
- Connecting to a host that kept tabs no window shows takes the first of
  them back instead of starting another shell; the rest come back beside it.
  The hosts page shows **◆ N kept there** on each such host.
- **Put away** (ctrl+shift+d, or the menu) takes a kept tab -- here or on
  dev -- off the window without ending it: the window lets go of its pty
  (Detach), the program runs on in its keeper. The menu lists put-away tabs
  under **PUT AWAY · STILL RUNNING**; a pick, or ctrl+shift+r (which brings
  back whichever went last, closed or put away), takes it back with its
  screen from the keeper. A tab that ended meanwhile says so instead of
  starting a stranger shell. Putting away the only tab leaves a fresh shell.
  A split puts away its focused pane, which comes back as a tab. Built:
  `PutAway`/`BringBack`/`AwayBack` (src/app/tabs.cpp), checked in the keep
  suite and live against a host.
- **Told when it ends.** A tab no window shows -- put away, or left running
  when hand closed -- is watched by its keeper for the shell's marks (OSC
  133 C/D, and the title the shell gives the command): a command that was
  running when the window let go, or that ran 10 s or more since, ends with
  a desktop notification (*✓ done on dev · cargo build*, *✗ failed (2)*).
  Only a keeper whose tab a window here had says it, so a host's keeper
  never notifies that host's desktop. `HAND_KEEP_NOTIFY=0` turns it off.
  Built: `keep::CommandWatch` (src/core/keep_watch.cpp).
- Closing the window, or quitting hand, leaves dev's tabs running on dev. The
  next time hand opens, it reconnects to them.
- *Disconnect dev* (on the strip menu) closes dev's tabs **here** and leaves
  them running there.

### 7.7 dev has no hand

The chip says **dev has no hand · Install**. hand checks dev's OS and CPU
(`uname -sm`), downloads the matching release from GitHub, and copies it to
`~/.local/bin/hand`. Before anything runs, it shows you the exact command.

*Built (first step):* a tab to dev that could not be kept because hand is
not there says **dev has no hand** with **install on dev**; the pane menu
has *Put hand on dev*. When dev's `uname -sm` is this machine's, this very
hand is streamed over ssh (BatchMode) to `~/.local/bin/.hand.new`, moved
into place in one step, and run once (`--version`); a keeper already
running the old one there upgrades itself. Then new tabs to dev are kept
there. Another OS or CPU says so (the GitHub download is next). Checked:
ssh suite; live with `HAND_LIVE_INSTALL=1`.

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
| update | the next start uses the new hand, and the tabs are untouched. The keeper becomes the new hand too, in place, without a tab noticing (§10.2). |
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

## 10. Robustness and upgrades

The keeper holds every tab, so it is the one process that must not fall
over, stall, or need a restart. Code: `core/keep.cpp`; checked by the
`keep_robust` suite (`src/cli/checks/keep_robust.cpp`).

### 10.1 Nothing a peer or a program does takes it down

| threat | what the keeper does |
|---|---|
| a link sends junk, speaks before `hello`, or says nothing for 5 s | that link is closed; its tabs detach, nothing ends |
| a handler throws (a bad pack, `bad_alloc`) | caught per link and per tab; only that link closes |
| a peer asks for a 65535×65535 grid | clamped to 2000×1000 (a screen's worth, ~48 MB of cells at most) |
| a list in a frame claims 4 billion entries | damage, not an allocation (toe's codec; fuzzed in `thp_test`) |
| a link stops reading | output stops at 256 KiB queued; at 64 MiB the link is dropped |
| a terminal stops acking (slow network) | past half a ring behind, it **skips ahead** with a fresh snapshot (THP §7); the program is never throttled by it |
| a program does not read its input | input waits in a per-tab queue (4 MiB), written as the tty takes it; never a blocking write |
| a program ignores SIGHUP | `end` sends SIGHUP (and to its foreground job), then SIGKILL after 3 s |
| programs end | reaped without the loop ever sleeping; a program that leaves its tty but lives on is reported ended and reaped later: no zombies |
| a window corrupts the shared ring's header | every bound comes from the capacity read once, in-process (`core/ring.hpp`) |
| out of file descriptors | a spare fd is released to accept and drop the waiting connection, so the loop never spins |
| a burst bigger than the ring's free room | the keeper reads only what fits; the rest waits in the kernel until room is made (covered) |
| too many links / tabs / layouts | 256 / 1024 / 64, refused politely |

Any terminal can show a kept tab: the keeper serves THP's `vt` snapshot
(toe's `vt_snapshot`: history, screen, cursor, modes, title, the alternate
screen with the primary under it), not only hand's toe packs.

### 10.2 Upgrading in place

On POSIX the keeper becomes a new binary **in the same process**. Every
pty, ring, socket, handed-off tab and half-arrived frame carries over
through `exec`, so windows notice nothing: the same link, mid-stream, keeps
going. The pid stays, so the programs stay its children and are reaped as
before.

1. The keeper writes its state (THP's own codec, versioned, unknown tails
   read as defaults) to a memfd, and marks the descriptors to keep across
   exec.
2. **Dry run.** It runs `<new binary> keep --verify-state FD` in a child.
   That process reads the whole state, checks every descriptor and maps
   every ring, and unpacks every screen. Only if it exits 0 does the keeper
   go on. Otherwise it puts every flag back and carries on as it was. The
   reason shows in `hand keep --status` and the log.
3. `exec <new binary> keep --resume FD`. The new image rebuilds the keeper
   from the state, as generation n+1.

It happens when:

- you ask: `hand keep --upgrade` (it signals SIGUSR2, then waits for the
  next generation to answer);
- or the binary the keeper runs is **replaced on disk**: a rebuild or a
  package update. Once the new file has sat still for 3 s, the keeper becomes
  it by itself. A version that failed its dry run is not tried again. Turn
  this off with `HAND_KEEP_AUTO_UPGRADE=0` or `hand keep --no-auto-upgrade`.

`hand keep --status` shows the pid, version, generation, uptime, the last
refused upgrade, and the tabs. The keeper logs one line per event to
`$XDG_RUNTIME_DIR/hand/keep.sock.log`, capped at about 1 MiB.

Windows has no exec that keeps handles and the pid, so the keeper there
upgrades when it has no tabs (§7.8).

## 11. Budgets

- Keystroke to echo, local: at most 50 µs on top of today (one local socket
  hop each way).
- Throughput, local: at least 90 % of today's `cat` speed. Parsing costs
  ~4 ns/byte and a socket copy ~0.1 ns/byte.
- Reattach after a hand restart: 20 tabs with 10k lines each in under 50 ms,
  because a pack unpacks without parsing.
- Keeper memory: the ring, plus the checkpoint, plus a toe model only while
  no one watches.

## 12. Phases

1. **Local keeper.** `hand keep`, the link codec, ring, attach, and
   checkpoints. hand's tabs become streams, closing a window keeps them, and a
   hand restart restores them. This works on all three OSes.
2. **Disk.** State file and reboot restore.
3. **Remote.** Built in the keeper: the bridge (`hand keep --stdio`),
   places (`reach`, `leave`, `places`, askpass `prompt`s), relaying,
   reconnect with backoff, resume by offset, a restarted place's new
   `instance`, open at a place, and carrying places through an upgrade in
   place (§14). To build in the window: the host chip, the prompt sheet,
   *New tab on…*, in-band discovery, channels (forwards, the agent).
4. **Many windows** in one hand, and moving tabs between them.
5. **Install and update** a remote hand.

Each phase ships on its own. A setting, `tabs.keep` (on by default), keeps
the old in-process ptys for anyone who wants them, and the headless suite
runs both ways.

## 13. Tests

Built: toe's `thp_test` (every message, the spec's vector, fuzzing in both
directions, records that grow inside lists, decoder handover) and
`paint_test` (`vt` snapshots, exact, on and off the alternate screen, 150
random streams). Also hand's `keep` suite (resume, checkpoints, handoff,
the app), `keep_robust` (`vt` for any terminal, hostile peers, stubborn
programs and zombies, a stalled reader, upgrade in place on request, on a
replaced binary, and refused by the dry run) and `keep_places` (relaying,
history, keys, open/size/end at a place, a dropped link resumed exactly
with late keys dropped, a restarted place, askpass right and wrong, handoff
of a relayed tab, an upgrade carrying the link, throughput and latency
through two keeper processes).

Planned:

- Codec: round trip plus a fuzz pass in the headless suite.
- Keeper in-process (a loopback link) under `--headless`:
  - attach, then detach, then reattach gives byte-exact screens;
  - ring overflow with no window gives the same screen as direct parsing;
  - `have` resume sends no snapshot;
  - kill-and-relaunch recovers the screen.
- Real processes (`ctest keep_*`): start a keeper, run `printf` in a tab,
  kill hand, start hand, and compare screens.
- Remote: built as the `keep_places` suite (below).

## 14. Places: how the keeper relays another computer's tabs

Code: `core/keep_relay.{hpp,cpp}` (the relay, the bridge, askpass),
`core/keep_wire.hpp` (the `x-hand-place` extension), `core/keep.cpp` (the
keeper as the relay's host). Checked by `keep_places`
(`src/cli/checks/keep_places.cpp`).

```
window ── handoff: the socket itself ── keeper here ── relay ── ssh ── hand keep --stdio ── keeper on dev ── pty
                                         │ one socket pair per relayed tab
                                         └ the keeper's end is the tab's "pty"
```

- **A relayed tab is a tab.** Each gets a socket pair. The keeper's end is
  the tab's pty: read into its ring, written with keys, handed to a window
  (THP §2.3) exactly like a pty. So rings, checkpoints, skip-ahead, handoff
  and upgrade in place have no relay case; a window reading a dev tab reads
  a local socket, as fast as a local tab.
- **Hop by hop** (THP §11). The relay resumes dev by dev's offsets; this
  keeper keeps its own copy. A hand restart needs no network. A dropped
  link costs no redraw. When dev skips ahead, its `vt` snapshot arrives as
  `RIS`, `CSI 3 J`, then the snapshot: the stream stays one stream.
- **Bytes mean what they say at one size only.** What a program printed was
  drawn for the size its tab had then; read by a screen of another size it
  is a scrambled screen (a box redrawn in place, a cursor addressed by
  row). So the stream never crosses a size change unread: the keeper reads
  what a tab printed into its own screen before the tab's grid changes (a
  tab handed to a window is read by that window: the keeper remembers where
  the grid changed and what it was, and if the window goes without another
  checkpoint, reads what came before the change at the old size), an
  `attach.have` from before the last change is answered with a snapshot at
  the size asked (THP version 2 says so of every host; a keeper from
  before it says so with `x-hand-sized`, and an older one still is asked
  for a snapshot whenever another window had the tab), a
  `vt` snapshot made at another size is rewrapped by the relay before a
  window here reads it, a `size` said while an attach waits for a window
  to let go is the size the attach is granted at, and the relay says its
  window's size again once dev grants the tab.
- **Flow.** dev's window is 128 KiB a tab, acked every 32, and only for
  bytes the tab's socket has taken: a window that reads slowly slows dev's
  sends, never the keeper. (Every tab of dev shares the one stream: what one
  tab has in flight is in front of every other tab's next byte, so little
  is.) That is for a dev that does not measure its link. One that does (a
  keeper, of a link that answers `ping`: below) has on its way what the link
  carries in a round trip and a moment whatever the window, and a window is
  then only what a round trip lets through: 128 KiB every 200 ms is 640
  KB/s, on a link of any speed. The relay's hello says a second window for
  such a keeper (`x-hand-window=8388608`; 2 MiB in 0.6.7, and an older keeper
  does not read it), which is what the relay will hold of a tab, twice what a keeper
  ever has on a link's way. A peer that sends past its window is dropped. A keeper never sends
  past a link's window by so much as a byte, and skips ahead with a
  snapshot only once the link has acked where its stream last started (THP
  §7): a link that stops reading is owed one snapshot and one window, not
  one after another for as long as the program prints. The relay acks a
  snapshot the moment the tab's socket has all of it: a program that has run
  past that screen leaves no output to follow it, and no other ack to give.
- **What is on its way.** The window is what a relay lets dev send ahead of
  what it has processed, the same on every link. What a network takes ahead
  of what it has carried is megabytes (a TCP send buffer, ssh's channel),
  and 128 KiB of it is 11 ms of a LAN and seconds of a phone. So dev
  measures the link (THP §7): a `ping` in its stream is a mark, the `pong`
  says all before it has arrived; what arrives over a span (a round trip, or
  50 ms: links pass bursts) is what the link carries, and a mark sent with
  nothing before it times the round trip. No more of a flood or a screen is
  on its way than the link carries in the round trip and 12 ms, between 8
  KiB and 4 MiB (1 MiB until 0.6.8: 5 MB/s at 200 ms there and back); a little (16
  KiB: an echo, a prompt) goes though the link is full, 16 KiB past that at
  most, all told (0.6.7: a program that prints a few KB at a time has little
  to say in every turn). A mark goes after every frame or
  so: what goes between two marks is a quarter of the 12 ms' worth, the link
  kept between 9 ms' worth standing in it and 12, and each answer lets that
  much more go. (Three quarters between marks left a quarter standing, and
  the answers of a link that is full the other way come later than that
  lasts: a wireless LAN that carries 11.6 MB/s stood empty a third of the
  time and was taken to carry 7.5.) Until a span has said what a link
  carries, a mark goes every 8 KiB: 64 KiB may be on its way till then, and
  with one mark in nearly all of that a link of 100 KB/s under a program
  printing 120 was not known for four seconds, up to 80 KB in front of a
  key (after 0.6.8: macOS's CI, a key's echo 420 ms at the median). (Until 0.6.7
  one mark followed a turn's whole burst and the next burst waited for its
  answer: nothing was on its way for a round trip in every burst, and a link
  of 2 MB/s, 40 ms each way, was taken to carry the 1.2 it was given.) While each span says more than
  the last, twice as much goes. Every 10 s a link that is never empty is let
  run empty for a moment and timed again (a trip timed behind what is on its
  way would let more be on its way). A mark not answered in 10 s counts as
  answered, and says nothing of what the link carries or how far it is. A
  span tells what the link carries when the link was full in it: when no
  more could go, or when what was on its way had been for longer than the
  round trip and 12 ms (it is queued somewhere). By the amount alone, a
  screenful sent at once on an empty link was a full link that carried
  next to nothing, and 8 KiB was on its way at most from then on. A span is
  counted on across a link that runs empty for less than 50 ms: a flood held
  to 8 KiB on its way empties a near link between one mark and the next, and
  counted anew each time no span was ever a span long -- whatever had put it
  at 8 KiB (one pong late by 50 ms under a listing) kept it there, a flood at
  7 MB/s on a LAN that carries 11.5. A span
  with a moment in it when dev had no more to send says the least the link
  carries, and lowers nothing. What a link is taken to carry is the most any
  of its last eight spans said: right for a link that passes bursts, and for
  half a second wrong for one that has come to carry less -- a TCP stream
  after a lost packet, an ssh that compresses when the lines printed stop
  being all alike. What is on its way is then the round trip's worth of a
  link that is no more, in front of every key. So (0.6.8): an answer more
  than 36 ms later than the round trip is late, and when every answer has
  been late for 100 ms and two round trips, with the link kept full all
  that while, what arrived meanwhile is what it carries and the spans that
  said more are forgotten. One late answer, or a burst of them, is a packet
  lost and sent again: the marks sent after it are answered in time. And
  answers can be late whatever stands in the link (a machine with no
  processor to spare gives them late): the forgetting is tried, and if the
  marks sent since, over 300 ms and four round trips, are all answered late
  still with less on its way, what was forgotten is remembered again and
  for 10 s an answer is late only by more than that (and a second trial that fails in that time is the last for 10 s) -- else less on its way is a link that stands
  empty for longer, which arrives as less again. Links to windows of the same computer are
  not measured. The
  keeper's log says what it found (`link 3 (hand): it carries 959 KB/s,
  round trip 2.4 ms: 27 KB on its way at most`), and with `HAND_LINK_TRACE`
  set says it twenty times a second while anything is on its way.
- **One stream, and a second.** A place's link is one ssh connection: one
  TCP stream. A packet lost in it holds back every tab's bytes behind it
  until it is sent again, and nothing a keeper does about what is on its way
  changes that. So a tab that floods while another tab of its place is shown
  goes by a second link: the relay runs the place's command once more (ssh
  with `ControlMaster=no`, a connection of its own) when a tab brings 256 KiB
  in half a second beside one that does not. The second link asks nobody
  anything: its askpass is answered only with what the keeper was given for
  these words before and saw let ssh in, else not at all; refused twice, it is
  not tried again on that first link.
  - dev's keeper knows nothing of it. It gives a tab to the link that
    attached it last and tells the one that had it (`taken`, THP §8). The
    relay asks the second link for the tab from where the first has brought
    it, reads on from the first until its `taken`, and skips of the second's
    stream what the first brought past that. It acks the second from where it
    was asked: dev counts that link's window from there. (Acked as the first
    was, the second was owed an ack that never came whenever a quarter of a
    megabyte was still to come by the first, and the tab stood still until it
    was "quiet" and went back.)
  - Keys typed into the tab meanwhile wait for the second link's `took`: sent
    on the first they could arrive after dev gave the tab away, and be
    dropped. Ten seconds at most.
  - Three seconds without a flood and the tab goes back the same way; a
    minute with no tab on it and the second link is closed.
  - It dies: its tabs go on by the first link from where they stood, the
    keys of the last second sent again if dev's count says they were lost
    (the newest 2 MiB of a tab's keys are kept for that, two seconds long;
    until 0.6.7 the first 256 pieces typed in any two seconds were, and a
    paste read in small pieces had its last keys kept 0.85 s of every 2).
    It does not carry over an upgrade in place: the next image asks the
    first link for its tabs, after a `ping` whose answer says the first has
    brought everything the last image asked of it.
  - `HAND_KEEP_SECOND=0` or `hand keep --one-link`: one link a place.

  Checked over a link that carries nothing for 250 ms after every 2 MB (a
  lost packet, made long): a key's echo in the tab beside a flood, worst 266
  to 276 ms by one link, 37 to 38 by two (`keep/places`, three runs). Plain
  ssh on a LAN with Wi-Fi at one end, a far tab's 60 frames a second beside a
  flood: a gap of 39 to 280 ms in 4 runs of 11 with both in one connection,
  none in 7 with the flood in its own (`tools/bench/ssh_gaps.py`). Over a
  real ssh through netem (`tools/bench/wan.sh`: 30 ms each way, 20 Mbit/s,
  one packet in 200 lost each way), a key's echo beside a flood, median of
  12, two rounds of three floods: 64 to 71 ms by two links (worst 70 to 129),
  101 to 154 by one (worst 197 to 278) -- and 133 to 259 by one (worst 168 to
  795) with 0.6.7's keeper there, which knew no late answers.
- **A turn of the loop.** One thread reads every program and serves every
  link. No more than 256 KiB of one program is read in a turn (a program
  that prints as fast as it is read never runs dry, and an empty ring has 8
  MiB of room), a ring is covered a 32nd at a time, and a turn of 25 ms or
  more is a line in the log with where it went (`a turn of the loop took 47
  ms: reading and serving 47 (a place 47), sending 0, the probe 0, disk 0`;
  for what a link said, also which message: `what a link said 54, 37 of it
  one message of type 0x0c`; timed from its decoding since 0.6.8, where a
  checkpoint's megabytes are moved).
- **A flood and the disk.** A tab is written to disk as its screen and the
  bytes since (THP §6.1), and a tail of more than a megabyte is folded into
  the screen first. Of a tab printing right now that was a ring's worth at
  once on the keeper's one thread (a turn of 57 to 64 ms in a Dev build,
  where every other turn is 3): it is written as the screen has it, with no
  tail, and again in its time. Of one that has stopped the tail is folded in
  a 32nd of the ring a turn, then written.
- **The disk, in a child.** A tab's file is its screen packed, a checksum
  of all of it, a write and an fsync, and the index is another fsync. On the
  keeper's one thread that was a turn of 61 ms with a busy disk (the median;
  a tenth of them over 130 ms, the longest 658), for
  every tab that had printed, every 30 s -- and every 2 s for the index
  while a tab of another machine printed, since the index held how far each
  such tab had come. A tab of another machine shown through that keeper
  stood still for each of them (of 1214 slow turns one keeper logged in
  three hours, 1118
  were the disk; no check saw it: they run with no disk). A keeper process
  (`hand keep`) forks: the child is the keeper as it stood, with none of its
  descriptors. It folds a long tail into its own copy of the screen, packs,
  sums and writes, and then becomes `hand keep --sync` for the fsync and the
  rename: while a copy of the keeper lives, every page the keeper writes to
  is copied first, and on a machine short of memory that is a wait too
  (turns of 79 to 167 ms while the child sat out its own fsync). That
  process exits 83 when the file is in its place, which is nobody else's 0.
  One child at a time; what came of it is known half a second later, and a
  child not done in a minute is given up on. The index goes before a tab
  that is only written again, and no longer says how far a place's tabs
  have printed (each tab's own file does, beside the screen it goes with).
  On `SIGTERM` and before an upgrade in place the keeper waits for its
  child, and at `SIGTERM` writes what is left itself. A keeper inside
  another program (the self-test's) and one on Windows write as before.
- **A checkpoint is taken, not copied.** A window's checkpoint is its
  screen with its history: 4 to 5 MB for ten thousand lines. The decoder
  copied it out of its buffer into a frame, out of the frame into the
  message, and the keeper out of the message into the tab: three times that
  much new memory in one turn (53 ms at the median with memory short, 315
  at the longest; the log names the message since 0.6.5, and with the disk
  gone every slow turn of that keeper was one of these). A frame that ends
  the buffer takes the buffer, a message's bytes take the frame's, the tab
  takes the message's (toe `thp.hpp`, `Decoder::next`).
- **Whose time a slow turn was.** The line a turn of 25 ms or more leaves
  in the log ends with how long the keeper's thread had a processor in it
  (`plat::thread_cpu_ns`): a turn that was the machine's -- every core
  compiling -- is not looked for in the keeper (0.6.6).
- **A screen in parts, and the screen alone** (`x-hand-parts`, which the
  relay lists). A snapshot is one frame, and with ten thousand wide lines
  above the screen it is megabytes in front of every other tab. dev sends it
  as `part`s of 64 KiB and the snapshot with the last of it, the other
  tabs' output between them (the tab with least to say goes first). A skip
  ahead is `thin`: the screen without its history, a few KB, because a
  flood that outruns the link is one skip after another. The whole follows
  once, when the program has stopped for a moment or the link has caught
  up, made at the end of what was printed (the ring is read up to there
  first, 256 KiB a turn). A relay whose link drops while its last snapshot
  was thin attaches again with no `have`.
- **A phone is shown the screen, then given the rest** (`x-hand-behind`). What
  is looked at is the last fifty lines, and it waited for ten thousand. An
  attach is answered with the screen and the 200 rows above it; the history
  follows as `part`s with `thin` 2 once the tab is quiet (150 ms at the
  soonest, a second at the latest), made where the stream stands, and the
  tab's output goes on in front of it: the phone puts it under what it shows
  and what was printed since on top. A phone more than 256 KB and 150 ms of its
  link behind is taken to where the tab stands: programs that print all they
  ever said again at a new size do that whenever a phone opens their tab. Over
  100 ms and 20 Mbit: the screen after 0.1 s (it was 0.73), such a program's
  end after 0.31 (1.24); over 200 ms and 6 Mbit, 0.5% lost: 0.21 (2.2 to 4.2)
  and 0.65 (4.7 to 7.0). Measured by hand-android's `native/tests/link.sh opens`.
  A phone that does not list it, and another machine's keeper that lists
  `x-hand-first`, are given the screen `thin` and then the whole in its place: a
  tab two computers away, the second 100 ms and 6 Mbit off, 0.1 s (1.4). The
  relay puts the whole in one synchronized frame, so it does not scroll by.
- **Held to the spec.** `ctest -R thp_conformance` runs toe's `thp-check`
  against `hand keep --stdio` (a scratch keeper): THP's rules as a
  terminal with no window sees them, byte for byte (THP §12.3).
  `ctest -R thp_terminal` is the other way round: the relay reaches
  `thp-check --terminal` as a place, and a terminal written in Python from
  the document alone (toe's `tools/thp_term.py`) shows that tab through
  the keeper, so the hello, the attach, the size said again after a
  screen made for another (THP §8 rule 3), the acks (never more than half
  the window behind, §7), the reconnect with `have` and a tab taken away
  are the relay's own. Then the keeper is that Python terminal's host.
- **The link drops.** Tabs stay. Keys typed meanwhile are dropped. A link
  that was up retries with backoff (¼ s, then 1, 2, 4 … 30 s); one that never came up
  is `failed` until reached again (a wrong password must not loop). The
  command gets EOF first, SIGTERM after 1 s, SIGKILL after 3 more.
- **A new instance** (dev rebooted, or its keeper was restarted) ends the
  old relayed tabs here and relays the new ones: ids are per instance.
- **Upgrade in place.** The link to dev, its command's pid and stderr, and
  every tab's socket ride through exec with the rest; dev never notices.
- **Commands.** `hand keep --reach dev [-- CMD...]` (asks on this tty if
  ssh needs it, waits until up or failed), `--leave dev`, `--status`,
  `--open [-- CMD...]` (a tab in this folder that no window shows yet:
  `ssh dev hand keep --open` leaves one on dev for the tabs page). The
  stock recipe runs `sh -lc` there with `~/.local/bin` and `~/bin` added
  to PATH (a real login profile did not add them), and says "hand is not
  installed there" rather than `exec: hand: not found`.
- **Measured** (Dev build, -O0, loopback): key to echo through both
  keepers and the bridge ~50 µs; a 2.7 MB flood ~40 MB/s end to end, which
  is far above any ssh link. Over a real LAN ssh (gigabit, Dev build):
  `--reach` up in ~0.6 s, key to echo ~1.2 ms median, `seq 1 300000`
  (2.4 MB) in ~220 ms -- faster than a plain `ssh host seq` with its login.
- **Against a real machine:** `HAND_LIVE_SSH=<host> HAND_ONLY_SUITE=24
  hand --headless --last-resort` (key login; hand on its PATH or in
  `~/.local/bin`). It runs with HOME at a scratch folder, so it never
  touches the shared ssh connections a running hand holds, and against a
  keeper of its own on that machine (`HAND_KEEP_THERE=<address>`, read by
  the ssh recipe), so the tabs that run there are never taken or ended.

Not yet: in-band discovery, channels, Windows (needs a socket pair
stand-in and CreateProcess for the command). The window side -- the card
and title of a tab kept there, *New tab kept on dev*, the sign-in sheet
(§7.3) -- is built.

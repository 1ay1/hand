#pragma once
// hand::fx — every effect hand performs, and nothing else.
//
// update() never touches the world: it returns a Cmd naming one of these
// (Cmd::run for one that must keep its order -- run on mayag's world lane,
// one worker, never the UI thread -- Cmd::task for one that may block for
// long), with the values it chose as arguments. They are the ONLY code under
// src/app that may write a pty, read or write a file, start a process or ask
// the OS anything (tests/purity.cmake); each is a plain function of its
// arguments, so the runtime can run it after the step that asked.
//
//   pty.cpp     spawn a shell / ssh, write, resize, probe what runs in a tab
//   store.cpp   hand.vibe and hosts.vibe: save, load, the host book
//   os.cpp      open a link, notify
//   ssh.cpp     a host's link (up, its round trip), the ports tunnels hold

#include <hand/app.hpp>
#include <hand/core/proc.hpp>

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace hand::fx {

using Sink = mayag::Sink<App::Msg>;

// ── ptys (src/app/fx/pty.cpp) ──────────────────────────────────────────────
/// Start the session's Launch on a new pty and say so (Spawned; an empty
/// pty: it did not start). A Cmd::task: conhost and the process take ~50 ms,
/// which must hold up neither a frame nor the world lane's pty writes.
void spawn(Sink out, SessionId sid, Launch l);
/// Start a spare shell for the next launch of `l` (Model::spare) and say so
/// (SpareReady). A Cmd::task, as spawn.
void warm(Sink out, Launch l);
/// PtyWaits when it has not all gone yet (a busy program, a busy keeper):
/// flushed again until it has.
std::optional<App::Msg> pty_write(mayag::CoOwned<Pty> pty, std::string bytes, SessionId sid);
std::optional<App::Msg> pty_flush(mayag::CoOwned<Pty> pty, SessionId sid);
/// Let go of a closing tab's pty here, on the world lane: its teardown
/// (closing the ConPTY, waiting on the shell) may take 250 ms.
void pty_release(mayag::CoOwned<Pty> pty);
/// ...a tab put away: the pty goes, the program stays in the keeper (Detach).
void pty_let_go(mayag::CoOwned<Pty> pty);
/// A spare shell became a tab: a keeper's no longer ends it with this window.
void pty_claim(mayag::CoOwned<Pty> pty);
/// What the tab's program calls it now, to the keeper that lists it (Pty::name).
void pty_name(mayag::CoOwned<Pty> pty, std::string title);
/// The screen as of tab offset `at` (a toe pack) to the keeper, so a later
/// window starts from it (tabs.keep). No-op for a pty of this window's own.
void pty_checkpoint(mayag::CoOwned<Pty> pty, std::uint64_t at, std::string pack);
/// ...while the window goes on: sent whole, nothing left queued in the way of
/// a later resize. ScreenUnsaved if it was skipped. A Cmd::task.
void pty_checkpoint_live(Sink out, mayag::CoOwned<Pty> pty, std::uint64_t at, std::string pack, SessionId sid);
/// The keeper's tabs no window shows, as KeptTabs (none running: empty). A Cmd::task.
void kept_tabs(Sink out, std::string address, std::string place);
/// The window's layout to the keeper (THP layout). A Cmd::run.
void save_layout(std::string address, std::string blob);
/// ...while the window goes on: LayoutUnsaved if it could not be had. A Cmd::task.
void save_layout_live(Sink out, std::string address, std::string blob);
/// A put-away tab, still running and free? As AwayBack (its title now). A Cmd::task.
void away_check(Sink out, msg::KeptTab t);
std::optional<App::Msg> pty_resize(mayag::CoOwned<Pty> pty, int cols, int rows, int px_w, int px_h, SessionId sid);
/// What runs in each tab now: the foreground process, (want_cwd: the shell
/// never sent OSC 7) the shell's folder, and (watch_ssh) the destination of
/// an `ssh ...` running there -- `launched` when ssh IS the tab's program
/// (a kept ssh tab a new window adopted). One Probed, only when something
/// changed.
struct ProbeTab {
    SessionId sid;
    std::optional<mayag::CoOwned<Pty>> pty;
    std::string was, was_cwd;
    bool want_cwd = false;
    bool watch_ssh = false;
    bool had_remote = false;
};
std::optional<App::Msg> probe(std::vector<ProbeTab> tabs);
/// The pty reader: a background stream for as long as the shell lives.
/// Coalesces bursts (cat of a big file) into one Output per wakeup, and keeps
/// ONE in flight: it reads on only once the UI has fed the last chunk (the
/// Output carries an OutputCredit; update gives it back). So a firehose
/// (`yes`) is throttled by the kernel's pty buffer -- the producer blocks --
/// instead of piling gigabytes into the mailbox, starving frames and parking
/// ctrl-C behind seconds of queued output.
void read_pty(Sink out, std::stop_token st, mayag::CoOwned<Pty> pty, SessionId sid);

// ── hand.vibe and hosts.vibe (src/app/fx/store.cpp) ───────────────────────
void save_config(Config c, std::string path);
/// The host book, read fresh (~/.ssh/config may have changed); with PuTTY and
/// MobaXterm's sessions too when `imports`.
App::Msg load_hosts(HostSources s, bool imports);
void record_use(HostSources s, Host h, std::int64_t now_s);
void set_pinned(HostSources s, Host h, bool pinned);
void save_host(HostSources s, Host h, std::string old_alias);
void remove_host(HostSources s, std::string alias);
void save_folder(HostSources s, Folder f, std::string old_name);
void remove_folder(HostSources s, std::string name);

// ── ssh (src/app/fx/ssh.cpp) ───────────────────────────────────────────────
/// The host's link: its shared connection up, then one timed round trip
/// (LinkProbed: up + rtt, or down + why). A Cmd::task: it may wait on ssh.
void probe_link(Sink out, Host h, HostBook book);
/// ...the same, returned (the self-test calls it directly).
App::LinkProbed probe_link_now(const Host& h, const HostBook& book);
/// Every listening TCP port and who holds it (the page's live tunnels).
void tunnel_scan(Sink out);

// ── places: tabs kept on other machines (src/app/fx/places.cpp) ──────────────
/// How they are doing, as PlaceNews on every change: a stream while this
/// window has a tab kept elsewhere.
void watch_places(Sink out, std::stop_token st, std::string address);
/// The keeper at `address` asks for a tab a window elsewhere wants, as
/// TabWanted (and TabGone): a stream while this window has a kept tab there.
void watch_wanted(Sink out, std::stop_token st, std::string address);
/// The screen of one tab of the keeper at `address`, as TabLook each time it
/// changes (a look: nothing is taken or resized): a stream while the tabs page
/// previews it.
void watch_look(Sink out, std::stop_token st, std::string address, std::uint64_t tab);
/// What every tab of the keeper at `address` shows now, in words, as TabGlance
/// (each once, then whenever it printed): a stream while the tabs page is in front.
void watch_glances(Sink out, std::stop_token st, std::string address);
/// A place's link is down: its keeper tries again now. A Cmd::task.
void retry_place(Sink out, std::string address, std::string place);
/// A relayed tab another machine's window took: shown here again. A Cmd::task.
void take_back(Sink out, std::string address, std::uint64_t tab);
/// A tab ended from the tabs page, wherever it runs (kept::end_tab). A Cmd::task.
void end_tab(Sink out, std::string address, std::uint64_t tab);
/// Answer ssh's question `id` at the keeper at `address`. A Cmd::task.
void answer_question(Sink out, std::string address, std::uint32_t id, std::string text, bool cancel);
/// This hand to `h`'s ~/.local/bin, when it is the same OS and CPU (uname
/// -sm), over ssh (BatchMode); HandInstalled. A Cmd::task.
void install_hand(Sink out, Host h, HostBook book);
/// This machine's keeper reaches `h`'s (ssh, as a tab kept there would), and
/// lists its tabs from then on; PlaceLinked. ssh's questions go to the window
/// (PlaceAsks). A Cmd::task.
void link_place(Sink out, Host h, HostBook book, std::string keep_address);
/// ...and lets go of it, under each of `names` (kept::leave_place). A Cmd::task.
void unlink_place(Sink out, std::string address, std::vector<std::string> names);

// ── the desktop (src/app/fx/os.cpp) ────────────────────────────────────────
/// A desktop notification (proc::notify), off the UI thread.
using DesktopNote = proc::DesktopNote;
void notify(DesktopNote n);
/// A link: `launcher` from hand.vibe, or the system's opener when it is empty.
void open_url(std::string launcher, std::string url);
/// Another window of hand, for every tab of `machine` (`hand --tabs-of`) -- or
/// for the tabs `machine` lists, one a line (detail::gather_spec).
void new_window(std::string machine);
/// The desktop's light / dark, as it changes (Desktop): a stream for as
/// long as a scheme pair is set.
void watch_desktop(Sink out, std::stop_token st);

}  // namespace hand::fx

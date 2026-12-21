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
//   pty.cpp     spawn a shell, write, resize, probe what runs in a tab
//   store.cpp   hand.vibe: save
//   os.cpp      open a link, notify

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
void pty_write(mayag::CoOwned<Pty> pty, std::string bytes);
/// Let go of a closing tab's pty here, on the world lane: its teardown
/// (closing the ConPTY, waiting on the shell) may take 250 ms.
void pty_release(mayag::CoOwned<Pty> pty);
/// A spare shell became a tab: a keeper's no longer ends it with this window.
void pty_claim(mayag::CoOwned<Pty> pty);
/// The screen as of tab offset `at` (a toe pack) to the keeper, so a later
/// window starts from it (tabs.keep). No-op for a pty of this window's own.
void pty_checkpoint(mayag::CoOwned<Pty> pty, std::uint64_t at, std::string pack);
/// The keeper's tabs no window shows, as KeptTabs (none running: empty). A Cmd::task.
void kept_tabs(Sink out, std::string address);
void pty_resize(mayag::CoOwned<Pty> pty, int cols, int rows, int px_w, int px_h);
/// What runs in each tab now: the foreground process, and (want_cwd: the
/// shell never sent OSC 7) the shell's folder. One Probed, only when
/// something changed.
struct ProbeTab {
    SessionId sid;
    std::optional<mayag::CoOwned<Pty>> pty;
    std::string was, was_cwd;
    bool want_cwd = false;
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

// ── hand.vibe (src/app/fx/store.cpp) ───────────────────────────────────────
void save_config(Config c, std::string path);

// ── the desktop (src/app/fx/os.cpp) ────────────────────────────────────────
/// A desktop notification (proc::notify), off the UI thread.
using DesktopNote = proc::DesktopNote;
void notify(DesktopNote n);
/// A link: `launcher` from hand.vibe, or the system's opener when it is empty.
void open_url(std::string launcher, std::string url);
/// The desktop's light / dark, as it changes (Desktop): a stream for as
/// long as a scheme pair is set.
void watch_desktop(Sink out, std::stop_token st);

}  // namespace hand::fx

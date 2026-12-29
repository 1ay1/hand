#pragma once
#include <mayag/core/target.hpp>
// hand::Pty — a shell on a pseudo-terminal.
//
// Two implementations, one interface: forkpty on POSIX (src/core/pty.cpp) and
// ConPTY on Windows (src/core/pty_win.cpp). The app only ever sees an opaque
// `fd` and a `pid`, so nothing above this header is platform-aware.
//
// Owns the master fd and the child pid. Reading happens on a background
// stream (see main.cpp), writing from the UI thread; both are plain fd I/O.

#include <mayag/core/sync.hpp>

#include <cstdint>
#include <chrono>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if MAYAG_OS_WINDOWS
// No <sys/types.h> on Windows. hand only ever stores a pid and compares it,
// so a plain int is the honest type; on POSIX it stays the real pid_t.
namespace hand {
using pty_pid_t = int;
}
#  define HAND_PID_T ::hand::pty_pid_t
#else
#  include <sys/types.h>
#  define HAND_PID_T ::pid_t
#endif

namespace hand {

/// The process id type: pid_t on POSIX, int on Windows.
using pid_t = HAND_PID_T;

/// What to start on a new pty.
struct PtySpec {
    int cols = 80, rows = 24;
    /// POSIX: empty means $SHELL, else /bin/sh.
    /// Windows: empty means %HAND_SHELL%, else pwsh, powershell, %COMSPEC%.
    std::string shell;
    std::vector<std::pair<std::string, std::string>> env;   ///< set in the child
    std::vector<std::string> args;                          ///< after argv[0]
    std::string cwd;                                        ///< "" = inherit
};

/// A pty another process runs (the keeper, THP §2.3), handed to this one.
struct PtyAdopt {
    /// POSIX: {master}; Windows: {input, output, process}. This Pty closes them.
    std::vector<std::intptr_t> handles;
    pid_t pid = -1;
    int kept = -1;   ///< the keeper link's slot (core/kept.hpp), which outlives nothing
};

/// A program on a pseudo-terminal, started when constructed.
///
/// Input waiting for a program to read it: bytes from `at` on.
struct PtyUnsent {
    std::string bytes;
    std::size_t at = 0;
};

/// Shared by the tab (writes, resizes) and its reader thread (reads, reaps)
/// as a mayag::CoOwned<Pty>, which needs mayag::Sync -- and jaal PROVES it
/// here, field by field, rather than taking anyone's word: the fd and pid are
/// `const` (fixed at construction, so no thread can write them), and what
/// changes, "the child was reaped" and the input still waiting, is a Cell each. Every member
/// function is a syscall the kernel makes thread-safe. (static_assert below.)
class Pty {
    struct Started { int fd = -1; pid_t pid = -1; int kept = -1; };
    explicit Pty(Started s) noexcept : master(s.fd), child(s.pid), kept(s.kept) {}
    [[nodiscard]] static Started start(const PtySpec& spec);
    [[nodiscard]] static Started adopt(const PtyAdopt& a);

  public:
    explicit Pty(const PtySpec& spec) : Pty(start(spec)) {}
    /// Take over a keeper's pty: this process reads and writes it, the
    /// keeper keeps the program (closing this Pty detaches, never kills).
    explicit Pty(const PtyAdopt& a) : Pty(adopt(a)) {}
    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;
    ~Pty();

    /// The shell a spec runs for `shell` (resolves $SHELL).
    [[nodiscard]] static std::string resolve_shell(std::string shell);

    /// Did the program start? (A failed spawn is a Pty with no fd.)
    [[nodiscard]] bool ok() const noexcept { return master >= 0; }
    [[nodiscard]] int fd() const noexcept { return master; }
    [[nodiscard]] pid_t pid() const noexcept { return child; }
    /// The child's exit code if it has exited (and reap it), else -1. Once it
    /// returns >= 0 the destructor leaves the pid alone: the OS may already
    /// have given that number to another process.
    int reap();

    /// Write `bytes`, in order, as fast as the program takes them. What it
    /// does not take within ~50 ms (it is busy; a big paste) waits here and
    /// goes with flush() -- never dropped, never a longer wait.
    void write(std::string_view bytes) const;
    /// The input still waiting (write), and on a kept tab what is queued for
    /// the keeper, as far as they go now; ~2 ms at most once it stalls.
    /// False: some still waits -- whoever wrote it flushes again (fx::pty_write).
    bool flush() const;
    /// Tell the child the new grid size (TIOCSWINSZ -> SIGWINCH;
    /// ResizePseudoConsole on Windows, where px_w/px_h are ignored).
    void resize(int cols, int rows, int px_w = 0, int px_h = 0) const;

    // ── a keeper's tab (kept >= 0; no-ops on this process's own pty) ───────
    /// Is the program the keeper's (it outlives this process)?
    [[nodiscard]] bool is_kept() const noexcept { return kept >= 0; }
    /// Output the keeper held that this window has not shown yet: the
    /// reader's first bytes, before any it reads itself. Taken once.
    [[nodiscard]] std::string prelude() const;
    /// The reader read `bytes` (after any LineFeeds translation): into the
    /// shared ring, so the keeper has them should this window go.
    void tee(std::string_view bytes) const;
    /// The tab offset of the prelude's first byte: a window that has shown
    /// n bytes since stands at origin() + n.
    [[nodiscard]] std::uint64_t origin() const;
    /// The screen as of offset `at` (a toe pack): what a later window
    /// starts from if the ring no longer reaches back that far.
    /// False: skipped, an earlier one is still on its way (send it again later).
    [[nodiscard]] bool checkpoint(std::uint64_t at, std::string pack) const;
    /// What its program calls the tab now, for the keeper's listing (kept::name).
    void name(std::string title) const;
    /// Wait until the keeper has it (and what was posted behind it), or has
    /// taken nothing for `patience`.
    void drain(std::chrono::milliseconds patience = std::chrono::seconds(10)) const;
    /// The tab is closed, not just this window: the program ends with this
    /// Pty instead of staying in the keeper.
    void end() const;
    /// A spare shell became a tab: it no longer ends with this window.
    void claim() const;

    // Public on purpose: these ARE the state, and they are what jaal checks.
    const int         master = -1;   ///< the pty's master fd (a table slot on Windows)
    const pid_t       child = -1;
    const int         kept = -1;     ///< the keeper link's slot (core/kept.hpp); -1: our own child
    mayag::Cell<bool> reaped;        ///< the reader reaped the child
    mutable mayag::Cell<PtyUnsent> unsent;   ///< input the program has not taken yet (write, flush)
};
static_assert(mayag::Sync<Pty>, "Pty must be safe to share between the tab and its reader");

/// Block until `fd` has data or `timeout_ms` passes; read what is there.
/// Returns false on EOF/error (the child is gone).
bool pty_read(int fd, std::string& out, int timeout_ms);

/// The OS handle to wait on for "this pty has output": the fd itself on
/// POSIX, the ConPTY output pipe HANDLE on Windows (where `fd` is only a
/// table index). Feed it to plat::wait_readable; -1 when the pty is closed.
[[nodiscard]] std::intptr_t pty_handle(int fd);

/// The reader's pty reads, with the line discipline's LF -> CR LF taken
/// over by hand while a flood runs (Linux; elsewhere plain pty_read).
///
/// With ONLCR on (every pty starts so) the kernel writes each line a
/// program prints as two driver writes, each a flip-buffer push and a
/// worker kick: `yes` into ANY terminal costs ~100 ms a MB of the writer's
/// own time, in the kernel, whatever the terminal does -- measured: the
/// same megabyte with ONLCR off takes ~1.3 ms. So once a burst passes
/// kBurst bytes, hand clears ONLCR on the pty and reads every LF as the CR
/// LF the kernel would have made of it (only while OPOST is on and ONLCR
/// off: a raw-mode program's LF stays a bare LF). CR CR LF draws as CR LF,
/// so bytes the kernel did translate (written before the switch) come out
/// the same.
///
/// The translation is decided when bytes are READ, the kernel's when they
/// were written, so ONLCR goes back to the kernel whenever the reader
/// rests -- the pty quiet, or the reader stopping at its cap -- draining
/// what the kernel holds first: no untranslated byte waits in the kernel
/// across a mode change hand did not see (`cat big; vim`).
class LineFeeds {
  public:
    explicit LineFeeds(int fd) noexcept : fd_(fd) {}
    ~LineFeeds();
    LineFeeds(const LineFeeds&) = delete;
    LineFeeds& operator=(const LineFeeds&) = delete;

    /// pty_read(fd, out, 0), translating what it appends while a flood
    /// runs. False on EOF/error (the child is gone).
    bool read(std::string& out);
    /// The reader rests (quiet, or held at its cap): ONLCR back to the
    /// kernel, and what the kernel holds drained into `out` (translated).
    /// False on EOF/error.
    bool rest(std::string& out);

    static constexpr std::size_t kBurst = 64u << 10;   ///< a flood: this much inside kBurstMs
    static constexpr int kBurstMs = 50;

  private:
    const int fd_;
    [[maybe_unused]] bool cleared_ = false;   ///< hand turned ONLCR off (and owes it back)
    [[maybe_unused]] bool ever_ = false;      ///< ...at some point: a program may have saved that state and restored it
    [[maybe_unused]] std::size_t burst_ = 0;
    [[maybe_unused]] std::int64_t burst_at_ms_ = 0;
};

/// Reap the child; its exit code, or -1 if still running.
int pty_reap(pid_t pid);

/// The foreground process group on the pty (the program you are talking to), -1 if none.
/// Windows has no process groups on a pty: the newest child of the shell is
/// reported instead, which answers the same question in practice.
[[nodiscard]] pid_t pty_foreground(int fd);
/// How the tty treats keys now, as THP `mode` flags (1 echo, 2 lines,
/// 4 secret: a line read with echo off); -1 when the OS will not say.
[[nodiscard]] int pty_mode(int fd);
/// A process's short name ("fish", "nvim"); "" when it is gone.
[[nodiscard]] std::string proc_name(pid_t pid);
/// A process's working directory ("/home/u/src"); "" when it is gone or the
/// OS will not say (Windows).
[[nodiscard]] std::string proc_cwd(pid_t pid);
/// A process's argv; empty when it is gone or not ours to read (Windows:
/// its image name alone).
[[nodiscard]] std::vector<std::string> proc_argv(pid_t pid);
/// Every process there is, other users' too; empty where the OS is not asked
/// (Windows) or does not say.
[[nodiscard]] std::vector<pid_t> proc_ids();

/// In a fork child, before exec: every signal disposition default, nothing
/// blocked (ignored signals survive exec; a child must not inherit hand's).
/// POSIX only; async-signal-safe.
void reset_signals() noexcept;

/// Run `argv` fully detached (nobody's child, stdio on /dev/null, no console):
/// never blocks on it, never leaves a zombie. For opening links,
/// notifications, a keeper. One implementation (proc_child.cpp).
void spawn_detached(const std::vector<std::string>& argv);

/// Stop this process's in-flight read on `fd` (ConPTY keeps one armed),
/// appending what it had already taken: before the pty is handed to
/// another reader, so no byte goes to a reader that will not show it.
/// The next pty_handle()/pty_read() arms again. No-op on POSIX.
void pty_pause(int fd, std::string& out);
/// The handles a keeper passes for `fd` (PtyAdopt::handles' order); empty
/// when there are none to pass. Still this Pty's: the caller dups them.
[[nodiscard]] std::vector<std::intptr_t> pty_handles(int fd);
/// "posix" | "conpty": which handles pty_handles() gives (THP Handoff::kind).
[[nodiscard]] const char* pty_kind() noexcept;

}  // namespace hand

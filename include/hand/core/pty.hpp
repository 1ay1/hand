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

/// A program on a pseudo-terminal, started when constructed.
///
/// Shared by the tab (writes, resizes) and its reader thread (reads, reaps)
/// as a mayag::CoOwned<Pty>, which needs mayag::Sync -- and jaal PROVES it
/// here, field by field, rather than taking anyone's word: the fd and pid are
/// `const` (fixed at construction, so no thread can write them), and the one
/// thing that changes, "the child was reaped", is a Cell. Every member
/// function is a syscall the kernel makes thread-safe. (static_assert below.)
class Pty {
    struct Started { int fd = -1; pid_t pid = -1; };
    explicit Pty(Started s) noexcept : master(s.fd), child(s.pid) {}
    [[nodiscard]] static Started start(const PtySpec& spec);

  public:
    explicit Pty(const PtySpec& spec) : Pty(start(spec)) {}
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

    /// Write all of `bytes` (retries on EINTR/EAGAIN, bounded).
    void write(std::string_view bytes) const;
    /// Tell the child the new grid size (TIOCSWINSZ -> SIGWINCH;
    /// ResizePseudoConsole on Windows, where px_w/px_h are ignored).
    void resize(int cols, int rows, int px_w = 0, int px_h = 0) const;

    // Public on purpose: these ARE the state, and they are what jaal checks.
    const int         master = -1;   ///< the pty's master fd (a table slot on Windows)
    const pid_t       child = -1;
    mayag::Cell<bool> reaped;        ///< the reader reaped the child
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
/// A process's short name ("fish", "nvim"); "" when it is gone.
[[nodiscard]] std::string proc_name(pid_t pid);

/// In a fork child, before exec: every signal disposition default, nothing
/// blocked (ignored signals survive exec; a child must not inherit hand's).
/// POSIX only; async-signal-safe.
void reset_signals() noexcept;

/// Run `argv` fully detached (double fork, setsid, stdio on /dev/null;
/// DETACHED_PROCESS on Windows): never blocks, never leaves a zombie.
/// For opening links, notifications.
void spawn_detached(const std::vector<std::string>& argv);

}  // namespace hand

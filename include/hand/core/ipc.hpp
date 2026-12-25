#pragma once
// hand::ipc — a local, owner-only byte stream between hand and its keeper.
//
// Windows: an overlapped named pipe, \\.\pipe\hand-keep-<user SID>, whose
// DACL admits that SID alone and which refuses remote clients.
// POSIX: a unix socket in a 0700 directory ($XDG_RUNTIME_DIR/hand, else
// /tmp/hand-<uid>), with the peer's uid checked on accept, and a lock file
// so one keeper serves a user.
//
// Non-blocking, for one-thread event loops: read() takes what has arrived,
// send() queues and pushes what the pipe takes, and readable()/writable()
// hand out what to wait on (wait_any). A Conn may be read on one thread
// while another writes it -- the two directions share no state.

#include <mayag/core/sync.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hand::ipc {

/// This user's keeper address (a pipe name / a socket path). `name` picks a
/// different one beside it ("keep-test-1": the self-test's own keepers).
[[nodiscard]] std::string keep_address(std::string_view name = "keep");

class Conn {
  public:
    Conn();
    ~Conn();
    Conn(Conn&&) noexcept;
    Conn& operator=(Conn&&) noexcept;
    Conn(const Conn&) = delete;
    Conn& operator=(const Conn&) = delete;

    /// Connect to `addr`; !ok() when nothing listens there.
    [[nodiscard]] static Conn connect(const std::string& addr);

    [[nodiscard]] bool ok() const noexcept;
    /// Append what has arrived, never blocking. 1: bytes appended,
    /// 0: nothing yet, -1: the other end is gone.
    /// (`most`: stop once about this many bytes came -- the next call has the rest)
    int read(std::string& out, std::size_t most = 1u << 20);
    /// What to wait on for "read() has something" (arms a read on Windows).
    [[nodiscard]] std::intptr_t readable();

    /// Queue `bytes` and push what the pipe takes now. False: broken.
    bool send(std::string_view bytes);
    /// Push more of the queue. False: broken.
    bool flush();
    [[nodiscard]] std::size_t queued() const noexcept;
    /// What to wait on for "flush() can progress"; -1 when nothing is queued.
    [[nodiscard]] std::intptr_t writable() const noexcept;
    /// send() and flush until all of it is gone (or timeout_ms, or broken).
    bool send_all(std::string_view bytes, int timeout_ms = 3000);
    /// Block up to timeout_ms for data, then read(). As read().
    int read_wait(std::string& out, int timeout_ms);

    // ── passing OS objects (THP §2.3 handoff) ──────────────────────────────
    // A handle crosses with the bytes that name it: give() before the send
    // that carries the message, take() once that message is decoded.
    //   POSIX    the fds ride the next send() as SCM_RIGHTS; a name is the
    //            fd's place among them
    //   Windows  each handle is duplicated into the peer process now; a name
    //            is the peer's own handle value
    // The caller keeps its own handles either way.

    /// Pass `hs` (fds / HANDLEs) to the peer: what to call them in the
    /// message. Empty when they could not be passed.
    [[nodiscard]] std::vector<std::uint64_t> give(std::span<const std::intptr_t> hs);
    /// The handles a message named, now this process's to close; -1 for
    /// one that did not arrive.
    [[nodiscard]] std::vector<std::intptr_t> take(std::span<const std::uint64_t> names);
    /// The peer's process id (0 when unknown).
    [[nodiscard]] std::uint32_t peer_pid() const noexcept;

    // ── surviving an exec (the keeper's in-place upgrade; POSIX) ────────────────
    /// The socket (-1 on Windows: no upgrade there).
    [[nodiscard]] std::intptr_t native() const noexcept;
    /// Bytes queued for the peer, not yet taken by the socket.
    [[nodiscard]] std::string_view unsent() const noexcept;
    /// Handles given (give()) that have not gone yet: an exec would lose them.
    [[nodiscard]] bool passing() const noexcept;
    /// A Conn over a socket another image of this program had open (its fd
    /// survived exec), with what that one still had queued for the peer.
    [[nodiscard]] static Conn resume(std::intptr_t fd, std::string unsent);

    struct Impl;
  private:
    explicit Conn(std::unique_ptr<Impl> p) noexcept;
    std::unique_ptr<Impl> p_;
    friend class Listener;
};

class Listener {
  public:
    Listener();
    ~Listener();
    Listener(Listener&&) noexcept;
    Listener& operator=(Listener&&) noexcept;

    /// Listen on `addr`. !ok() when another process already serves it
    /// (one keeper per user) or the address cannot be made private.
    [[nodiscard]] static Listener listen(const std::string& addr);
    [[nodiscard]] bool ok() const noexcept;
    /// What to wait on for "accept() has a connection".
    [[nodiscard]] std::intptr_t acceptable() const noexcept;
    /// The next connection, if one is waiting.
    std::optional<Conn> accept();

    // surviving an exec, as Conn's: the socket, the lock that makes this the
    // one keeper, and the path (unlinked when the last image lets go)
    [[nodiscard]] std::intptr_t native() const noexcept;
    [[nodiscard]] std::intptr_t lock_native() const noexcept;
    [[nodiscard]] std::string path() const;
    [[nodiscard]] static Listener resume(std::intptr_t fd, std::intptr_t lock, std::string path);

    struct Impl;
  private:
    std::unique_ptr<Impl> p_;
};

/// One thing to wait on: a handle from readable()/writable()/acceptable().
/// `out`: POSIX polls the fd for writability (Windows events carry their
/// direction already).
struct Wait {
    std::intptr_t h = -1;
    bool out = false;
};
/// Wait until one of `ws` is ready or timeout_ms passes; `ready[i]` tells
/// which. -1 timeout means forever. Entries with h == -1 are skipped.
void wait_any(std::span<const Wait> ws, int timeout_ms, std::vector<char>& ready);

/// Close a handle take() gave (an fd / a HANDLE).
void close_handle(std::intptr_t h) noexcept;

/// Keep `h` open across exec (true) or close it there (false, the default
/// for every handle this module makes). False when it could not be set.
bool set_inherit(std::intptr_t h, bool on) noexcept;

}  // namespace hand::ipc

// It owns its socket / pipe and its lock: moved whole to whichever thread accepts.
MAYAG_SENDABLE(hand::ipc::Listener);

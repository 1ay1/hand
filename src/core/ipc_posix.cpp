// hand::ipc — POSIX: unix sockets in a private directory (include/hand/core/ipc.hpp).
// The sockets, the handles they carry and the waits are jaal's, through
// <mayag/core/os.hpp>; here is what hand puts on them: the directory, the
// queue of what is not sent yet, and the lock that makes one keeper.

#include <mayag/core/os.hpp>
#include <mayag/core/target.hpp>
#include <hand/core/ipc.hpp>

#if !MAYAG_OS_WINDOWS

#include <cstdlib>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <vector>

namespace hand::ipc {

namespace os = mayag::os;

namespace {

/// The private directory the socket lives in: made 0700 and checked to be
/// ours and private, or "" (never listen or connect through a directory
/// another user could swap the socket in).
std::string private_dir() {
    std::string dir;
    if (const char* x = std::getenv("XDG_RUNTIME_DIR"); x != nullptr && *x == '/') dir = std::string{x} + "/hand";
    else dir = "/tmp/hand-" + std::to_string(::getuid());
    (void)::mkdir(dir.c_str(), 0700);
    struct stat st{};
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) return {};
    if ((st.st_mode & 077) != 0 && ::chmod(dir.c_str(), 0700) != 0) return {};
    return dir;
}

/// Wait for one side of `s`, at most `ms`.
void wait_for(const os::local_stream& s, os::interest what, long long ms) {
    std::array<os::wait_item, 1> w{{{.h = s.handle().get(), .what = what}}};
    (void)os::wait_once(w, std::chrono::milliseconds(ms));
}

}  // namespace

std::string keep_address(std::string_view name) {
    const std::string dir = private_dir();
    return dir.empty() ? std::string{} : dir + "/" + std::string{name} + ".sock";
}

// ── Conn ────────────────────────────────────────────────────────────────────

struct Conn::Impl {
    os::local_stream s;
    /// Queued, not yet taken by the socket: wq[head..]. What the socket took
    /// stays at the front until it is half of the string, then goes in one
    /// move -- erasing it at every write moved the rest each time, and a
    /// queue of megabytes (a snapshot, a checkpoint, a flood behind a slow
    /// pipe) that a socket takes 64 KB at a time was megabytes moved per write.
    std::string wq;
    std::size_t head = 0;
    [[nodiscard]] std::size_t left() const noexcept { return wq.size() - head; }
    [[nodiscard]] char* next() noexcept { return wq.data() + head; }
    /// handles to ride the byte at `at` of what is left, in order; our own dups
    struct Ride { std::size_t at = 0; std::vector<os::owned_handle> hs; };
    std::vector<Ride> rides;
    std::vector<os::owned_handle> got;   ///< handles received, not yet taken, in arrival order
    explicit Impl(os::local_stream c) : s(std::move(c)) {}

    /// Drop `n` written bytes off the queue (and the rides with them).
    void consumed(std::size_t n) {
        head += n;
        if (head == wq.size()) {
            wq.clear();
            head = 0;
        } else if (head >= (64u << 10) && head * 2 >= wq.size()) {
            wq.erase(0, head);
            head = 0;
        }
        for (Ride& r : rides) r.at -= n;
    }
};

Conn::Conn() = default;
Conn::~Conn() = default;
Conn::Conn(Conn&&) noexcept = default;
Conn& Conn::operator=(Conn&&) noexcept = default;
Conn::Conn(std::unique_ptr<Impl> p) noexcept : p_(std::move(p)) {}

Conn Conn::connect(const std::string& addr) {
    auto s = os::local_stream::connect(addr);
    if (!s) return {};
    return Conn{std::make_unique<Impl>(std::move(*s))};
}

bool Conn::ok() const noexcept { return p_ != nullptr && static_cast<bool>(p_->s); }

std::uint32_t Conn::peer_pid() const noexcept {
    if (!ok()) return 0;
    const auto who = p_->s.peer();
    return who ? static_cast<std::uint32_t>(who->process) : 0;
}

std::vector<std::uint64_t> Conn::give(std::span<const std::intptr_t> hs) {
    if (!ok() || hs.empty() || hs.size() > os::local_stream::max_passed) return {};
    Impl::Ride r{.at = p_->left(), .hs = {}};
    std::vector<std::uint64_t> names;
    for (const std::intptr_t h : hs) {
        os::owned_handle d{::fcntl(static_cast<int>(h), F_DUPFD_CLOEXEC, 0)};   // ours to close once sent
        if (!d) return {};
        r.hs.push_back(std::move(d));
        names.push_back(names.size());
    }
    p_->rides.push_back(std::move(r));
    return names;
}

std::vector<std::intptr_t> Conn::take(std::span<const std::uint64_t> names) {
    // fds arrive in the order they were given, ahead of (or with) the bytes
    // of the message that names them: take that message's share, in order
    std::vector<std::intptr_t> out;
    if (!ok()) return out;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (p_->got.empty()) out.push_back(-1);
        else {
            out.push_back(p_->got.front().release());
            p_->got.erase(p_->got.begin());
        }
    }
    return out;
}

void close_handle(std::intptr_t h) noexcept {
    if (h >= 0) ::close(static_cast<int>(h));
}

int Conn::read(std::string& out, std::size_t most) {
    if (!ok()) return -1;
    const std::size_t before = out.size();
    char buf[65536];
    for (;;) {
        const auto n = p_->s.read_some(buf, sizeof buf, p_->got);
        if (n && *n > 0) {
            out.append(buf, *n);
            if (out.size() - before >= most) return 1;
            continue;
        }
        if (out.size() > before) return 1;   // what came first, then the end next call
        return !n && n.error().code == std::errc::operation_would_block ? 0 : -1;
    }
}

std::intptr_t Conn::readable() { return native(); }

bool Conn::flush() {
    if (!ok()) return false;
    while (p_->left() != 0) {
        // a write stops short of the next byte that carries handles, and that
        // byte goes by itself with them on it
        const bool ride = !p_->rides.empty() && p_->rides.front().at == 0;
        os::result<std::size_t> n;
        if (ride) {
            std::vector<os::borrowed_handle> hs;
            for (const auto& h : p_->rides.front().hs) hs.push_back(h.borrow());
            n = p_->s.send_with(hs, p_->next(), 1);
            if (n) p_->rides.erase(p_->rides.begin());   // sent: the kernel holds its own now
        } else {
            n = p_->s.write_some(p_->next(), p_->rides.empty() ? p_->left() : std::min(p_->left(), p_->rides.front().at));
        }
        if (n && *n > 0) {
            p_->consumed(*n);
            continue;
        }
        return !n && n.error().code == std::errc::operation_would_block;
    }
    return true;
}

bool Conn::send(std::string_view bytes) {
    if (!ok()) return false;
    p_->wq.append(bytes);
    return flush();
}

std::size_t Conn::queued() const noexcept { return ok() ? p_->left() : 0; }

std::intptr_t Conn::writable() const noexcept { return ok() && p_->left() != 0 ? native() : -1; }

bool Conn::send_all(std::string_view bytes, int timeout_ms) {
    if (!send(bytes)) return false;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (queued() > 0) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        if (left.count() <= 0) return false;
        wait_for(p_->s, os::interest::write, left.count());
        if (!flush()) return false;
    }
    return true;
}

int Conn::read_wait(std::string& out, int timeout_ms) {
    const int r = read(out);
    if (r != 0) return r;
    if (timeout_ms < 0) timeout_ms = 1 << 30;
    wait_for(p_->s, os::interest::read, timeout_ms);
    return read(out);
}

// ── Listener ────────────────────────────────────────────────────────────────

struct Listener::Impl {
    os::owned_handle lock;   // (closed last: that releases the flock)
    os::local_listener l;
    std::string path;
    ~Impl() {
        if (!l) return;
        l.close();
        os::remove_socket_path(path);
    }
};

Listener::Listener() = default;
Listener::~Listener() = default;
Listener::Listener(Listener&&) noexcept = default;
Listener& Listener::operator=(Listener&&) noexcept = default;

Listener Listener::listen(const std::string& addr) {
    Listener l;
    if (addr.empty()) return l;
    auto p = std::make_unique<Impl>();
    // One keeper per user: whoever holds the lock serves; the socket path
    // is only (re)made by the holder, so a stale one from a crash is fine.
    // flock, not jaal's file lock: the lock is the open file's, so it goes
    // with the fd through an exec, and it is what the keepers before this one
    // take -- a record lock would let one of them serve beside us.
    const std::string lockpath = addr + ".lock";
    p->lock = os::owned_handle{::open(lockpath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600)};
    if (!p->lock || ::flock(p->lock.get(), LOCK_EX | LOCK_NB) != 0) return l;
    if (addr.size() > os::max_socket_path()) return l;
    os::remove_socket_path(addr);
    auto s = os::local_listener::listen(addr);
    if (!s) return l;
    (void)::chmod(addr.c_str(), 0600);
    p->l = std::move(*s);
    p->path = addr;
    l.p_ = std::move(p);
    return l;
}

bool Listener::ok() const noexcept { return p_ != nullptr && static_cast<bool>(p_->l); }

std::intptr_t Listener::acceptable() const noexcept { return native(); }

std::optional<Conn> Listener::accept() {
    while (ok()) {
        auto c = p_->l.accept();
        if (!c || !*c) return std::nullopt;
        // the directory is private; this is the belt to its braces
        if (const auto who = (*c)->peer(); who && who->same_user) return Conn{std::make_unique<Conn::Impl>(std::move(**c))};
    }
    return std::nullopt;
}

// ── surviving an exec ─────────────────────────────────────────────────────────────

std::intptr_t Conn::native() const noexcept { return ok() ? p_->s.handle().get() : -1; }
std::string_view Conn::unsent() const noexcept { return ok() ? std::string_view{p_->wq}.substr(p_->head) : std::string_view{}; }
bool Conn::passing() const noexcept { return ok() && !p_->rides.empty(); }

Conn Conn::resume(std::intptr_t fd, std::string unsent) {
    if (fd < 0) return {};
    auto p = std::make_unique<Impl>(os::local_stream::adopt(static_cast<int>(fd)));
    p->wq = std::move(unsent);
    return Conn{std::move(p)};
}

std::intptr_t Listener::native() const noexcept { return ok() ? p_->l.handle().get() : -1; }
std::intptr_t Listener::lock_native() const noexcept { return p_ ? p_->lock.get() : -1; }
std::string Listener::path() const { return p_ ? p_->path : std::string{}; }

Listener Listener::resume(std::intptr_t fd, std::intptr_t lock, std::string path) {
    Listener l;
    if (fd < 0 || lock < 0) return l;
    auto p = std::make_unique<Impl>();
    p->l = os::local_listener::adopt(static_cast<int>(fd));
    p->lock = os::owned_handle{static_cast<int>(lock)};
    p->path = std::move(path);
    (void)::fcntl(p->lock.get(), F_SETFD, FD_CLOEXEC);
    l.p_ = std::move(p);
    return l;
}

bool set_inherit(std::intptr_t h, bool on) noexcept {
    if (h < 0) return false;
    const int fd = static_cast<int>(h);
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFD, on ? (flags & ~FD_CLOEXEC) : (flags | FD_CLOEXEC)) == 0;
}

// ── waiting ─────────────────────────────────────────────────────────────────

void wait_any(std::span<const Wait> ws, int timeout_ms, std::vector<char>& ready) {
    ready.assign(ws.size(), 0);
    // (a signal ends the wait: the keeper's loop looks at what its handlers set)
    std::vector<os::wait_item> items(ws.size());
    for (std::size_t i = 0; i < ws.size(); ++i)
        items[i] = {.h = static_cast<int>(ws[i].h), .what = ws[i].out ? os::interest::write : os::interest::read};
    const auto n = os::wait_once(items, timeout_ms < 0 ? os::wait_timeout{} : os::wait_timeout{std::chrono::milliseconds(timeout_ms)});
    if (!n || *n == 0) return;
    for (std::size_t i = 0; i < ws.size(); ++i) ready[i] = items[i].ready ? 1 : 0;
}

}  // namespace hand::ipc

#endif  // !MAYAG_OS_WINDOWS

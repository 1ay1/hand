// hand::ipc — POSIX: unix sockets in a private directory (include/hand/core/ipc.hpp).

#include <mayag/core/target.hpp>
#include <hand/core/ipc.hpp>

#if !MAYAG_OS_WINDOWS

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <vector>

namespace hand::ipc {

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

void nonblock(int fd) {
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

bool same_user(int fd) {
#if MAYAG_OS_LINUX
    ucred c{};
    socklen_t n = sizeof c;
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c, &n) == 0 && c.uid == ::getuid();
#else
    uid_t uid = 0;
    gid_t gid = 0;
    return ::getpeereid(fd, &uid, &gid) == 0 && uid == ::getuid();
#endif
}

}  // namespace

std::string keep_address(std::string_view name) {
    const std::string dir = private_dir();
    return dir.empty() ? std::string{} : dir + "/" + std::string{name} + ".sock";
}

// ── Conn ────────────────────────────────────────────────────────────────────

struct Conn::Impl {
    int fd = -1;
    /// Queued, not yet taken by the socket: wq[head..]. What the socket took
    /// stays at the front until it is half of the string, then goes in one
    /// move -- erasing it at every write moved the rest each time, and a
    /// queue of megabytes (a snapshot, a checkpoint, a flood behind a slow
    /// pipe) that a socket takes 64 KB at a time was megabytes moved per write.
    std::string wq;
    std::size_t head = 0;
    [[nodiscard]] std::size_t left() const noexcept { return wq.size() - head; }
    [[nodiscard]] char* next() noexcept { return wq.data() + head; }
    /// fds to ride the byte at `at` of what is left (SCM_RIGHTS), in order; owned dups
    struct Ride { std::size_t at = 0; std::vector<int> fds; };
    std::vector<Ride> rides;
    std::vector<int> got;   ///< fds received, not yet taken, in arrival order
    explicit Impl(int f) : fd(f) {}
    ~Impl() {
        if (fd >= 0) ::close(fd);
        for (const Ride& r : rides)
            for (int f : r.fds) ::close(f);
        for (int f : got) ::close(f);
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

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
    if (addr.empty()) return {};
    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    if (addr.size() >= sizeof sa.sun_path) return {};
    std::memcpy(sa.sun_path, addr.c_str(), addr.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return {};
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&sa), sizeof sa) != 0) {
        ::close(fd);
        return {};
    }
    nonblock(fd);
    return Conn{std::make_unique<Impl>(fd)};
}

bool Conn::ok() const noexcept { return p_ != nullptr && p_->fd >= 0; }

std::uint32_t Conn::peer_pid() const noexcept {
    if (!ok()) return 0;
#if MAYAG_OS_LINUX
    ucred c{};
    socklen_t n = sizeof c;
    return ::getsockopt(p_->fd, SOL_SOCKET, SO_PEERCRED, &c, &n) == 0 ? static_cast<std::uint32_t>(c.pid) : 0;
#elif defined(LOCAL_PEERPID)
    pid_t pid = 0;
    socklen_t n = sizeof pid;
    return ::getsockopt(p_->fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &n) == 0 ? static_cast<std::uint32_t>(pid) : 0;
#else
    return 0;
#endif
}

std::vector<std::uint64_t> Conn::give(std::span<const std::intptr_t> hs) {
    if (!ok() || hs.empty()) return {};
    Impl::Ride r{.at = p_->left(), .fds = {}};
    std::vector<std::uint64_t> names;
    for (const std::intptr_t h : hs) {
        const int d = ::fcntl(static_cast<int>(h), F_DUPFD_CLOEXEC, 0);   // ours to close once sent
        if (d < 0) {
            for (int f : r.fds) ::close(f);
            return {};
        }
        r.fds.push_back(d);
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
            out.push_back(p_->got.front());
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
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int) * 16)];
    for (;;) {
        iovec iov{buf, sizeof buf};
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = ctl;
        mh.msg_controllen = sizeof ctl;
#ifdef MSG_CMSG_CLOEXEC
        const ssize_t n = ::recvmsg(p_->fd, &mh, MSG_CMSG_CLOEXEC);
#else
        const ssize_t n = ::recvmsg(p_->fd, &mh, 0);
#endif
        if (n > 0)
            for (cmsghdr* c = CMSG_FIRSTHDR(&mh); c != nullptr; c = CMSG_NXTHDR(&mh, c))
                if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                    const std::size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                    for (std::size_t i = 0; i < k; ++i) {
                        int f = -1;
                        std::memcpy(&f, CMSG_DATA(c) + i * sizeof(int), sizeof f);
                        ::fcntl(f, F_SETFD, FD_CLOEXEC);
                        p_->got.push_back(f);
                    }
                }
        if (n > 0) {
            out.append(buf, static_cast<std::size_t>(n));
            if (out.size() - before >= most) return 1;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return out.size() > before ? 1 : 0;
        return out.size() > before ? 1 : -1;   // EOF: what came first, then -1 next call
    }
}

std::intptr_t Conn::readable() { return ok() ? p_->fd : -1; }

bool Conn::flush() {
    if (!ok()) return false;
    while (p_->left() != 0) {
        // a write stops short of the next byte that carries fds, and that
        // byte goes in a sendmsg of its own with them attached
        std::size_t len = p_->left();
        Impl::Ride* ride = nullptr;
        for (Impl::Ride& r : p_->rides) {
            if (r.at == 0) { ride = &r; break; }
            len = std::min(len, r.at);
            break;
        }
        ssize_t n = 0;
        if (ride != nullptr) {
            iovec iov{p_->next(), 1};
            msghdr mh{};
            mh.msg_iov = &iov;
            mh.msg_iovlen = 1;
            std::vector<char> ctl(CMSG_SPACE(sizeof(int) * ride->fds.size()));
            mh.msg_control = ctl.data();
            mh.msg_controllen = ctl.size();
            cmsghdr* c = CMSG_FIRSTHDR(&mh);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int) * ride->fds.size());
            std::memcpy(CMSG_DATA(c), ride->fds.data(), sizeof(int) * ride->fds.size());
            n = ::sendmsg(p_->fd, &mh, kSendFlags);
            if (n > 0) {   // sent: the kernel holds its own references now
                for (int f : ride->fds) ::close(f);
                p_->rides.erase(p_->rides.begin());
            }
        } else {
            n = ::send(p_->fd, p_->next(), len, kSendFlags);
        }
        if (n > 0) {
            p_->consumed(static_cast<std::size_t>(n));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
        return false;
    }
    return true;
}

bool Conn::send(std::string_view bytes) {
    if (!ok()) return false;
    p_->wq.append(bytes);
    return flush();
}

std::size_t Conn::queued() const noexcept { return ok() ? p_->left() : 0; }

std::intptr_t Conn::writable() const noexcept { return ok() && p_->left() != 0 ? p_->fd : -1; }

bool Conn::send_all(std::string_view bytes, int timeout_ms) {
    if (!send(bytes)) return false;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (queued() > 0) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        if (left.count() <= 0) return false;
        pollfd p{p_->fd, POLLOUT, 0};
        (void)::poll(&p, 1, static_cast<int>(left.count()));
        if (!flush()) return false;
    }
    return true;
}

int Conn::read_wait(std::string& out, int timeout_ms) {
    const int r = read(out);
    if (r != 0) return r;
    pollfd p{p_->fd, POLLIN, 0};
    (void)::poll(&p, 1, timeout_ms);
    return read(out);
}

// ── Listener ────────────────────────────────────────────────────────────────

struct Listener::Impl {
    int fd = -1;
    int lock = -1;
    /// A descriptor held in reserve: out of fds, accept() fails with EMFILE
    /// and the connection stays queued -- poll says "ready" forever and the
    /// loop spins. Closing the spare makes room to accept and drop it.
    int spare = -1;
    std::string path;
    ~Impl() {
        if (fd >= 0) {
            ::close(fd);
            (void)::unlink(path.c_str());
        }
        if (lock >= 0) ::close(lock);   // releases the flock
        if (spare >= 0) ::close(spare);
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
    const std::string lockpath = addr + ".lock";
    p->lock = ::open(lockpath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (p->lock < 0 || ::flock(p->lock, LOCK_EX | LOCK_NB) != 0) return l;
    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    if (addr.size() >= sizeof sa.sun_path) return l;
    std::memcpy(sa.sun_path, addr.c_str(), addr.size() + 1);
    (void)::unlink(addr.c_str());
    p->fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (p->fd < 0) return l;
    if (::bind(p->fd, reinterpret_cast<const sockaddr*>(&sa), sizeof sa) != 0 || ::listen(p->fd, 16) != 0) {
        ::close(p->fd);
        p->fd = -1;
        return l;
    }
    (void)::chmod(addr.c_str(), 0600);
    nonblock(p->fd);
    p->path = addr;
    p->spare = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    l.p_ = std::move(p);
    return l;
}

bool Listener::ok() const noexcept { return p_ != nullptr && p_->fd >= 0; }

std::intptr_t Listener::acceptable() const noexcept { return ok() ? p_->fd : -1; }

std::optional<Conn> Listener::accept() {
    if (!ok()) return std::nullopt;
    for (;;) {
        const int fd = ::accept(p_->fd, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            if ((errno == EMFILE || errno == ENFILE) && p_->spare >= 0) {
                // out of descriptors: take the one waiting and turn it away
                ::close(p_->spare);
                const int drop = ::accept(p_->fd, nullptr, nullptr);
                if (drop >= 0) ::close(drop);
                p_->spare = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
            }
            return std::nullopt;
        }
        if (!same_user(fd)) {   // the directory is private; this is the belt to its braces
            ::close(fd);
            continue;
        }
        nonblock(fd);
        return Conn{std::make_unique<Conn::Impl>(fd)};
    }
}

// ── surviving an exec ─────────────────────────────────────────────────────────────

std::intptr_t Conn::native() const noexcept { return ok() ? p_->fd : -1; }
std::string_view Conn::unsent() const noexcept { return ok() ? std::string_view{p_->wq}.substr(p_->head) : std::string_view{}; }
bool Conn::passing() const noexcept { return ok() && !p_->rides.empty(); }

Conn Conn::resume(std::intptr_t fd, std::string unsent) {
    if (fd < 0) return {};
    nonblock(static_cast<int>(fd));
    auto p = std::make_unique<Impl>(static_cast<int>(fd));
    p->wq = std::move(unsent);
    return Conn{std::move(p)};
}

std::intptr_t Listener::native() const noexcept { return ok() ? p_->fd : -1; }
std::intptr_t Listener::lock_native() const noexcept { return p_ ? p_->lock : -1; }
std::string Listener::path() const { return p_ ? p_->path : std::string{}; }

Listener Listener::resume(std::intptr_t fd, std::intptr_t lock, std::string path) {
    Listener l;
    if (fd < 0 || lock < 0) return l;
    auto p = std::make_unique<Impl>();
    p->fd = static_cast<int>(fd);
    p->lock = static_cast<int>(lock);
    p->path = std::move(path);
    nonblock(p->fd);
    (void)::fcntl(p->lock, F_SETFD, FD_CLOEXEC);
    p->spare = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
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
    std::vector<pollfd> ps;
    std::vector<std::size_t> idx;
    for (std::size_t i = 0; i < ws.size(); ++i)
        if (ws[i].h != -1) {
            ps.push_back(pollfd{static_cast<int>(ws[i].h), static_cast<short>(ws[i].out ? POLLOUT : POLLIN), 0});
            idx.push_back(i);
        }
    const int r = ::poll(ps.data(), ps.size(), timeout_ms);
    if (r <= 0) return;
    for (std::size_t k = 0; k < ps.size(); ++k)
        if (ps[k].revents != 0) ready[idx[k]] = 1;
}

}  // namespace hand::ipc

#endif  // !MAYAG_OS_WINDOWS

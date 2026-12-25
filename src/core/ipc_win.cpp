// hand::ipc — Windows: overlapped named pipes (include/hand/core/ipc.hpp).

#include <mayag/core/target.hpp>
#include <hand/core/ipc.hpp>

#if MAYAG_OS_WINDOWS

#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <utility>

namespace hand::ipc {

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

/// This process's user SID as a string ("S-1-5-21-..."); "" if unknown.
std::string user_sid() {
    HANDLE tok = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &tok) == FALSE) return {};
    DWORD n = 0;
    (void)::GetTokenInformation(tok, TokenUser, nullptr, 0, &n);
    std::vector<char> buf(n);
    std::string out;
    if (n > 0 && ::GetTokenInformation(tok, TokenUser, buf.data(), n, &n) != FALSE) {
        LPSTR s = nullptr;
        if (::ConvertSidToStringSidA(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &s) != FALSE) {
            out = s;
            ::LocalFree(s);
        }
    }
    ::CloseHandle(tok);
    return out;
}

}  // namespace

std::string keep_address(std::string_view name) {
    const std::string sid = user_sid();
    return "\\\\.\\pipe\\hand-" + std::string{name} + "-" + (sid.empty() ? std::string{"user"} : sid);
}

// ── Conn ────────────────────────────────────────────────────────────────────

struct Conn::Impl {
    HANDLE h = INVALID_HANDLE_VALUE;
    bool server = false;   ///< this end was accepted (the peer is the client)
    // read side (one thread)
    HANDLE rev = nullptr;
    OVERLAPPED rov{};
    bool rpending = false;
    bool rbroken = false;
    std::array<char, 65536> rbuf{};
    // write side (one thread)
    HANDLE wev = nullptr;
    OVERLAPPED wov{};
    bool wpending = false;
    bool wbroken = false;
    std::string wbuf;   ///< in flight
    std::string wq;     ///< queued behind it

    explicit Impl(HANDLE handle) : h(handle) {
        rev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        wev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        rov.hEvent = rev;
        wov.hEvent = wev;
    }
    ~Impl() {
        if (h != INVALID_HANDLE_VALUE) {
            ::CancelIoEx(h, nullptr);
            DWORD got = 0;
            if (rpending) (void)::GetOverlappedResult(h, &rov, &got, TRUE);
            if (wpending) (void)::GetOverlappedResult(h, &wov, &got, TRUE);
            ::CloseHandle(h);
        }
        if (rev != nullptr) ::CloseHandle(rev);
        if (wev != nullptr) ::CloseHandle(wev);
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    /// Issue a read unless one is in flight. False: broken.
    bool arm() {
        if (rpending || rbroken) return !rbroken;
        rov.Offset = rov.OffsetHigh = 0;
        if (::ReadFile(h, rbuf.data(), static_cast<DWORD>(rbuf.size()), nullptr, &rov) != FALSE ||
            ::GetLastError() == ERROR_IO_PENDING) {
            rpending = true;
            return true;
        }
        rbroken = true;
        return false;
    }
    /// 1 bytes taken, 0 in flight, -1 broken.
    int harvest(std::string& out) {
        if (!rpending) return 0;
        DWORD got = 0;
        if (::GetOverlappedResult(h, &rov, &got, FALSE) == FALSE) {
            const DWORD e = ::GetLastError();
            if (e == ERROR_IO_INCOMPLETE) return 0;
            rpending = false;
            if (e == ERROR_MORE_DATA) {
                out.append(rbuf.data(), rbuf.size());
                return 1;
            }
            rbroken = true;
            return -1;
        }
        rpending = false;
        out.append(rbuf.data(), got);
        return 1;
    }
};

Conn::Conn() = default;
Conn::~Conn() = default;
Conn::Conn(Conn&&) noexcept = default;
Conn& Conn::operator=(Conn&&) noexcept = default;
Conn::Conn(std::unique_ptr<Impl> p) noexcept : p_(std::move(p)) {}

Conn Conn::connect(const std::string& addr) {
    const std::wstring name = widen(addr);
    for (int tries = 0; tries < 20; ++tries) {
        const HANDLE h = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                                       nullptr);
        if (h != INVALID_HANDLE_VALUE) return Conn{std::make_unique<Impl>(h)};
        if (::GetLastError() != ERROR_PIPE_BUSY) return {};
        (void)::WaitNamedPipeW(name.c_str(), 100);   // every instance busy: one frees in a moment
    }
    return {};
}

bool Conn::ok() const noexcept { return p_ != nullptr && p_->h != INVALID_HANDLE_VALUE; }

std::uint32_t Conn::peer_pid() const noexcept {
    if (!ok()) return 0;
    ULONG pid = 0;
    const BOOL got = p_->server ? ::GetNamedPipeClientProcessId(p_->h, &pid) : ::GetNamedPipeServerProcessId(p_->h, &pid);
    return got != FALSE ? static_cast<std::uint32_t>(pid) : 0;
}

std::vector<std::uint64_t> Conn::give(std::span<const std::intptr_t> hs) {
    // Pushed, not pulled: the peer never names a value in OUR table (which
    // could be closed and reused before it asked). The pipe admits this
    // user alone, so the peer is ours to open.
    const std::uint32_t pid = peer_pid();
    if (pid == 0) return {};
    const HANDLE self = ::GetCurrentProcess();
    const HANDLE peer = pid == ::GetCurrentProcessId() ? self : ::OpenProcess(PROCESS_DUP_HANDLE, FALSE, pid);
    if (peer == nullptr) return {};
    std::vector<std::uint64_t> out;
    for (const std::intptr_t h : hs) {
        HANDLE theirs = nullptr;
        if (::DuplicateHandle(self, reinterpret_cast<HANDLE>(h), peer, &theirs, 0, FALSE, DUPLICATE_SAME_ACCESS) == FALSE) {
            // all or nothing: what went across is closed there again
            for (const std::uint64_t v : out)
                (void)::DuplicateHandle(peer, reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(v)), nullptr, nullptr, 0,
                                        FALSE, DUPLICATE_CLOSE_SOURCE);
            out.clear();
            break;
        }
        out.push_back(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(theirs)));
    }
    if (peer != self) ::CloseHandle(peer);
    return out;
}

std::vector<std::intptr_t> Conn::take(std::span<const std::uint64_t> names) {
    std::vector<std::intptr_t> out;
    for (const std::uint64_t v : names) out.push_back(v != 0 ? static_cast<std::intptr_t>(v) : -1);   // already ours
    return out;
}

void close_handle(std::intptr_t h) noexcept {
    if (h != -1 && h != 0) ::CloseHandle(reinterpret_cast<HANDLE>(h));
}

int Conn::read(std::string& out, std::size_t most) {
    if (!ok()) return -1;
    const std::size_t before = out.size();
    for (;;) {
        if (!p_->rpending && !p_->arm()) break;
        const int r = p_->harvest(out);
        if (r < 0) break;
        if (r == 0) return out.size() > before ? 1 : 0;   // in flight: its event will say
        if (out.size() - before >= most) return 1;
    }
    return out.size() > before ? 1 : -1;   // what arrived before the break first; -1 next call
}

std::intptr_t Conn::readable() {
    if (!ok()) return -1;
    if (!p_->arm()) ::SetEvent(p_->rev);   // broken: wake the waiter, its read reports it
    return reinterpret_cast<std::intptr_t>(p_->rev);
}

bool Conn::flush() {
    if (!ok() || p_->wbroken) return false;
    for (;;) {
        if (p_->wpending) {
            DWORD put = 0;
            if (::GetOverlappedResult(p_->h, &p_->wov, &put, FALSE) == FALSE) {
                if (::GetLastError() == ERROR_IO_INCOMPLETE) return true;
                p_->wpending = false;
                p_->wbroken = true;
                return false;
            }
            p_->wpending = false;
            p_->wbuf.erase(0, put);   // a pipe takes it all, but never assume
        }
        if (p_->wbuf.empty()) {
            if (p_->wq.empty()) return true;
            p_->wbuf.swap(p_->wq);
        }
        p_->wov.Offset = p_->wov.OffsetHigh = 0;
        const DWORD n = static_cast<DWORD>(std::min<std::size_t>(p_->wbuf.size(), 1u << 20));
        if (::WriteFile(p_->h, p_->wbuf.data(), n, nullptr, &p_->wov) == FALSE && ::GetLastError() != ERROR_IO_PENDING) {
            p_->wbroken = true;
            return false;
        }
        p_->wpending = true;
    }
}

bool Conn::send(std::string_view bytes) {
    if (!ok() || p_->wbroken) return false;
    p_->wq.append(bytes);
    return flush();
}

std::size_t Conn::queued() const noexcept { return ok() ? p_->wbuf.size() + p_->wq.size() : 0; }

std::intptr_t Conn::writable() const noexcept {
    return ok() && p_->wpending ? reinterpret_cast<std::intptr_t>(p_->wev) : -1;
}

bool Conn::send_all(std::string_view bytes, int timeout_ms) {
    if (!send(bytes)) return false;
    const ULONGLONG until = ::GetTickCount64() + static_cast<ULONGLONG>(timeout_ms);
    while (queued() > 0) {
        const ULONGLONG now = ::GetTickCount64();
        if (now >= until) return false;
        (void)::WaitForSingleObject(p_->wev, static_cast<DWORD>(until - now));
        if (!flush()) return false;
    }
    return true;
}

int Conn::read_wait(std::string& out, int timeout_ms) {
    const int r = read(out);
    if (r != 0) return r;
    (void)::WaitForSingleObject(reinterpret_cast<HANDLE>(readable()),
                                timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms));
    return read(out);
}

// ── Listener ────────────────────────────────────────────────────────────────

struct Listener::Impl {
    std::wstring name;
    std::string sddl;
    HANDLE pending = INVALID_HANDLE_VALUE;   ///< the instance waiting for its client
    HANDLE ev = nullptr;
    OVERLAPPED ov{};
    bool connecting = false;

    ~Impl() {
        if (pending != INVALID_HANDLE_VALUE) {
            ::CancelIoEx(pending, nullptr);
            ::CloseHandle(pending);
        }
        if (ev != nullptr) ::CloseHandle(ev);
    }

    /// A new instance, listening. `first`: fail if the name is taken.
    bool make(bool first) {
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!sddl.empty() &&
            ::ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr) != FALSE)
            sa.lpSecurityDescriptor = sd;
        pending = ::CreateNamedPipeW(name.c_str(),
                                     PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                                     PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                     PIPE_UNLIMITED_INSTANCES, 256 * 1024, 256 * 1024, 0, &sa);
        if (sd != nullptr) ::LocalFree(sd);
        if (pending == INVALID_HANDLE_VALUE) return false;
        ov = OVERLAPPED{};
        ov.hEvent = ev;
        ::ResetEvent(ev);
        connecting = false;
        if (::ConnectNamedPipe(pending, &ov) != FALSE) {
            ::SetEvent(ev);
        } else {
            const DWORD e = ::GetLastError();
            if (e == ERROR_IO_PENDING) connecting = true;
            else if (e == ERROR_PIPE_CONNECTED) ::SetEvent(ev);
            else ::SetEvent(ev);   // let accept() find out and make another
        }
        return true;
    }
};

Listener::Listener() = default;
Listener::~Listener() = default;
Listener::Listener(Listener&&) noexcept = default;
Listener& Listener::operator=(Listener&&) noexcept = default;

Listener Listener::listen(const std::string& addr) {
    Listener l;
    auto p = std::make_unique<Impl>();
    p->name = widen(addr);
    const std::string sid = user_sid();
    // Only this user (and SYSTEM, as every object): not "Everyone may read",
    // which is the default a named pipe gets.
    p->sddl = sid.empty() ? std::string{} : "D:P(A;;GA;;;" + sid + ")(A;;GA;;;SY)";
    p->ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (p->ev == nullptr || !p->make(true)) return l;
    l.p_ = std::move(p);
    return l;
}

bool Listener::ok() const noexcept { return p_ != nullptr; }

std::intptr_t Listener::acceptable() const noexcept { return ok() ? reinterpret_cast<std::intptr_t>(p_->ev) : -1; }

std::optional<Conn> Listener::accept() {
    if (!ok() || p_->pending == INVALID_HANDLE_VALUE) return std::nullopt;
    if (p_->connecting) {
        DWORD n = 0;
        if (::GetOverlappedResult(p_->pending, &p_->ov, &n, FALSE) == FALSE) {
            if (::GetLastError() == ERROR_IO_INCOMPLETE) return std::nullopt;
            // that client gave up: recycle the instance
            ::CloseHandle(p_->pending);
            p_->pending = INVALID_HANDLE_VALUE;
            (void)p_->make(false);
            return std::nullopt;
        }
    } else if (::WaitForSingleObject(p_->ev, 0) != WAIT_OBJECT_0) {
        return std::nullopt;
    }
    const HANDLE got = std::exchange(p_->pending, INVALID_HANDLE_VALUE);
    (void)p_->make(false);
    auto c = std::make_unique<Conn::Impl>(got);
    c->server = true;
    return Conn{std::move(c)};
}

// ── waiting ─────────────────────────────────────────────────────────────────

void wait_any(std::span<const Wait> ws, int timeout_ms, std::vector<char>& ready) {
    ready.assign(ws.size(), 0);
    std::vector<HANDLE> hs;
    std::vector<std::size_t> idx;
    for (std::size_t i = 0; i < ws.size(); ++i)
        if (ws[i].h != -1) {
            hs.push_back(reinterpret_cast<HANDLE>(ws[i].h));
            idx.push_back(i);
        }
    if (hs.empty()) {
        mayag::pause_for(std::chrono::milliseconds(timeout_ms < 0 ? 1000 : timeout_ms));
        return;
    }
    // WaitForMultipleObjects takes 64: more than that and the first 64 are
    // waited on briefly, everything polled after.
    const DWORD n = static_cast<DWORD>(std::min<std::size_t>(hs.size(), MAXIMUM_WAIT_OBJECTS));
    DWORD t = timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms);
    if (hs.size() > n) t = std::min<DWORD>(t, 5);
    const DWORD r = ::WaitForMultipleObjects(n, hs.data(), FALSE, t);
    if (r == WAIT_FAILED) {
        mayag::pause_for(std::chrono::milliseconds(1));
        return;
    }
    for (std::size_t k = 0; k < hs.size(); ++k)
        if (::WaitForSingleObject(hs[k], 0) == WAIT_OBJECT_0) ready[idx[k]] = 1;
}

// ── surviving an exec: POSIX only (Windows has no exec that keeps handles
// and the pid; the keeper there upgrades when it has no tabs) ────────────────────
std::intptr_t Conn::native() const noexcept { return -1; }
std::string_view Conn::unsent() const noexcept { return {}; }
bool Conn::passing() const noexcept { return false; }
Conn Conn::resume(std::intptr_t, std::string) { return {}; }
std::intptr_t Listener::native() const noexcept { return -1; }
std::intptr_t Listener::lock_native() const noexcept { return -1; }
std::string Listener::path() const { return {}; }
Listener Listener::resume(std::intptr_t, std::intptr_t, std::string) { return {}; }
bool set_inherit(std::intptr_t, bool) noexcept { return false; }

}  // namespace hand::ipc

#endif  // MAYAG_OS_WINDOWS

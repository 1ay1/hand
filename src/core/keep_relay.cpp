// hand::keep::Relay -- places: other hosts' tabs as this keeper's own
// (src/core/keep_relay.hpp says how; THP §11 says why).

#include "keep_relay.hpp"

#include <hand/core/keep.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/pty.hpp>

#include <mayag/core/target.hpp>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>

#if !MAYAG_OS_WINDOWS
#  include <csignal>
#  include <fcntl.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <sys/wait.h>
#  include <unistd.h>
extern char** environ;
#endif

namespace hand::keep {

namespace {

namespace thp = toe::thp;
using Clock = Relay::Clock;
using TabId = thp::TabId;
using namespace std::chrono_literals;

constexpr std::size_t kMaxPlaces = 32;
constexpr std::uint64_t kWindow = 4u << 20;          ///< what we let dev send unacked (a 100 ms link at 40 MB/s)
constexpr std::uint64_t kAckEvery = kWindow / 4;     ///< acks only keep dev's window open: rarely
constexpr std::size_t kQueueCap = kWindow + (1u << 20);   ///< a tab's output not yet in its socket (dev respects the window)
constexpr std::size_t kErrTail = 2048;               ///< what we keep of the command's stderr
constexpr std::size_t kInputChunk = 64u << 10;
constexpr auto kBackoffMin = 1s;
constexpr auto kBackoffMax = 30s;
constexpr auto kKillGrace = 3s;
constexpr std::string_view kVt = "vt";
constexpr std::string_view kReset = "\x1b" "c" "\x1b[3J";   ///< before a mid-stream snapshot: RIS, then the history too

#if !MAYAG_OS_WINDOWS
/// socketpair / pipe, close-on-exec (and non-blocking if asked), the portable
/// way: SOCK_CLOEXEC, SOCK_NONBLOCK and pipe2 are Linux's, not the Mac's.
void seal(const int (&fds)[2], bool nonblock) {
    for (int fd : fds) {
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
        if (nonblock) (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
}
int socket_pair(int (&sv)[2], bool nonblock) {
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    seal(sv, nonblock);
    return 0;
}
int pipe_cloexec(int (&fds)[2]) {
    if (::pipe(fds) != 0) return -1;
    seal(fds, false);
    return 0;
}
#endif

enum class Tag : std::uint8_t { link_in, link_out, err_in, tab_in, tab_out };
std::uint64_t tag(Tag t, std::size_t place, std::size_t tab = 0) {
    return (static_cast<std::uint64_t>(t) << 56) | (static_cast<std::uint64_t>(place & 0xffffff) << 32) | (tab & 0xffffffffu);
}

std::string last_line(std::string_view s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.remove_suffix(1);
    const auto nl = s.find_last_of("\r\n");
    if (nl != std::string_view::npos) s.remove_prefix(nl + 1);
    return std::string{s.substr(0, 300)};
}

void close_fd(int& fd) {
#if !MAYAG_OS_WINDOWS
    if (fd >= 0) ::close(fd);
#endif
    fd = -1;
}

/// One of a place's tabs: its remote id, our end of its socket, and where
/// dev's stream stands.
struct RTab {
    TabId local{};
    std::uint64_t remote = 0;
    int k = -1;                    ///< our end of the tab's socket (the keeper holds the other)
    std::string kq;                ///< dev's output not yet taken by the socket
    std::uint64_t rat = 0;         ///< dev's offset of the next byte we get: `have` on reattach
    std::uint64_t acked = 0;       ///< the last ack sent
    bool attached = false;         ///< on this link
    /// Ours to show: opened through us, or wanted here (a window showed it,
    /// typed into it) -- until another machine's window takes it. Only such
    /// a tab is shown again by itself when the link comes back; one dev
    /// lists from elsewhere is listed here, not taken.
    bool mine = false;
    bool far_shown = false;        ///< another window there shows it (another machine's): not free here either
    bool fresh = true;             ///< nothing written yet: a first snapshot needs no reset
    bool ended = false;            ///< dev said so: close k once kq is out
    bool shut = false;             ///< the keeper closed its end: nothing more to read
    std::int32_t code = -1;
    std::uint16_t cols = 80, rows = 24;
    std::string title, cwd, program;
    [[nodiscard]] std::uint64_t written() const noexcept { return rat - kq.size(); }
};

struct Place {
    std::string name;
    std::vector<std::string> argv;
    ext::PlaceInfo::State state = ext::PlaceInfo::State::connecting;
    std::string detail, who, instance;
#if !MAYAG_OS_WINDOWS
    pid_t pid = -1;
#endif
    ipc::Conn conn;
    int err = -1;
    std::string errtail;
    thp::Decoder<thp::Down> in;
    bool greeted = false;
    bool ever_up = false;
    int tries = 0;
    Clock::time_point retry_at{};
    std::vector<RTab> tabs;
    struct Pending { std::uint64_t link = 0; std::uint32_t req = 0; };
    std::map<std::uint32_t, Pending> opens;   ///< by the req we sent dev
    std::uint32_t next_req = 1;
    std::vector<std::uint64_t> ends;          ///< tabs to end at dev once the link is up

    [[nodiscard]] bool up() const noexcept { return state == ext::PlaceInfo::State::up; }
    RTab* remote(std::uint64_t id) {
        for (RTab& t : tabs)
            if (t.remote == id) return &t;
        return nullptr;
    }
    template <thp::Message M>
    void send(const M& m) {
        if (conn.ok()) (void)conn.send(thp::encode(m));
    }
};

/// A command of ours that is leaving: its stdin closed (ssh delivers what
/// was queued and goes), SIGTERM after a moment, SIGKILL after a grace.
struct Leaving {
#if !MAYAG_OS_WINDOWS
    pid_t pid = -1;
#endif
    Clock::time_point since{};
    int stage = 0;   ///< 0: told by EOF, 1: SIGTERM sent, 2: SIGKILL sent
};
constexpr auto kLeaveEof = 1s;

// ── the state an upgrade carries (THP's codec, like keep.cpp's) ─────────────

struct SavedRTab {
    std::uint64_t local = 0, remote = 0;
    std::int64_t k = -1;
    std::string kq;
    std::uint64_t rat = 0, acked = 0;
    std::uint8_t fresh = 1, ended = 0;
    std::int32_t code = -1;
    std::uint16_t cols = 80, rows = 24;
    std::string title, cwd, program;
    auto fields(this auto& s) {
        return std::tie(s.local, s.remote, s.k, s.kq, s.rat, s.acked, s.fresh, s.ended, s.code, s.cols, s.rows, s.title, s.cwd, s.program);
    }
};
struct SavedPlace {
    std::string name;
    std::vector<std::string> argv;
    std::uint8_t state = 0;
    std::string detail, who, instance;
    std::int32_t pid = -1;
    std::int64_t fd = -1, err = -1;
    std::string unsent, pending, errtail;
    std::uint8_t greeted = 0, ever_up = 0;
    std::int32_t tries = 0;
    std::int64_t retry_ms = 0;   ///< from now
    std::vector<SavedRTab> tabs;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> opens;   ///< req -> (link << 32 | their req)
    std::uint32_t next_req = 1;
    std::vector<std::uint64_t> ends;
    auto fields(this auto& s) {
        return std::tie(s.name, s.argv, s.state, s.detail, s.who, s.instance, s.pid, s.fd, s.err, s.unsent, s.pending, s.errtail,
                        s.greeted, s.ever_up, s.tries, s.retry_ms, s.tabs, s.opens, s.next_req, s.ends);
    }
};
struct SavedRelay {
    std::uint32_t format = 1;
    std::vector<SavedPlace> places;
    std::vector<std::int32_t> leaving;
    auto fields(this auto& s) { return std::tie(s.format, s.places, s.leaving); }
};

std::optional<SavedRelay> read_saved(std::string_view blob, std::string* why) {
    SavedRelay s;
    if (blob.empty()) return s;
    thp::wire::Reader r{blob};
    r.get_fields(s);
    if (!r.ok() || s.format != 1) {
        if (why != nullptr) *why = "the relay's state is not one this binary reads";
        return std::nullopt;
    }
    return s;
}

}  // namespace

// ═════════════════════════════════════════════════════════════════════════════

struct Relay::Impl {
    Host& host;
    std::string address, exe;
    std::vector<Place> places;
    std::vector<Leaving> leaving;
    std::string scratch;

    Impl(Host& h, std::string a, std::string e) : host(h), address(std::move(a)), exe(std::move(e)) {}

    ~Impl() {
        for (Place& p : places) {
            stop(p);
            for (RTab& t : p.tabs) close_fd(t.k);
        }
#if !MAYAG_OS_WINDOWS
        for (const Leaving& l : leaving)
            if (l.pid > 0) {
                (void)::kill(l.pid, SIGKILL);
                (void)::waitpid(l.pid, nullptr, 0);
            }
#endif
    }

    void note(const std::string& s) { host.relay_note(s); }

    Place* place(std::string_view name) {
        for (Place& p : places)
            if (p.name == name) return &p;
        return nullptr;
    }
    std::pair<Place*, RTab*> find(TabId local) {
        for (Place& p : places)
            for (RTab& t : p.tabs)
                if (t.local == local) return {&p, &t};
        return {nullptr, nullptr};
    }

    // ── the command ────────────────────────────────────────────────────────

    /// Run the place's command: its stdin and stdout one end of a socket
    /// pair (the link), its stderr a pipe (what it says when it fails), no
    /// controlling tty -- ssh asks through askpass instead.
    bool start(Place& p) {
        stop(p);
        p.in = {};
        p.greeted = false;
        p.errtail.clear();
        p.state = ext::PlaceInfo::State::connecting;
        p.detail = "connecting";
        for (RTab& t : p.tabs) t.attached = false;
#if MAYAG_OS_WINDOWS
        p.state = ext::PlaceInfo::State::failed;
        p.detail = "places are not on Windows yet";
        return false;
#else
        if (p.argv.empty()) {
            p.state = ext::PlaceInfo::State::failed;
            p.detail = "no way to reach it is known";
            return false;
        }
        const std::string path = plat::find_program(p.argv.front());
        if (path.empty()) {
            p.state = ext::PlaceInfo::State::failed;
            p.detail = p.argv.front() + " is not installed";
            return false;
        }
        int sv[2] = {-1, -1}, ep[2] = {-1, -1};
        if (socket_pair(sv, false) != 0) {
            p.state = ext::PlaceInfo::State::failed;
            p.detail = std::string{"no socket: "} + std::strerror(errno);
            return false;
        }
        if (pipe_cloexec(ep) != 0) {
            ::close(sv[0]);
            ::close(sv[1]);
            p.state = ext::PlaceInfo::State::failed;
            p.detail = std::string{"no pipe: "} + std::strerror(errno);
            return false;
        }
        // everything the child needs, made before fork: after it only
        // async-signal-safe calls (the keeper may live in a threaded process)
        std::vector<std::string> env;
        for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
            const std::string_view kv{*e};
            if (kv.starts_with("SSH_ASKPASS=") || kv.starts_with("SSH_ASKPASS_REQUIRE=") || kv.starts_with("HAND_ASKPASS")) continue;
            env.emplace_back(kv);
        }
        env.push_back("SSH_ASKPASS=" + exe);
        env.emplace_back("SSH_ASKPASS_REQUIRE=force");
        env.push_back("HAND_ASKPASS=" + address);
        env.push_back("HAND_ASKPASS_PLACE=" + p.name);
        std::vector<char*> cenv, cargv;
        for (std::string& s : env) cenv.push_back(s.data());
        cenv.push_back(nullptr);
        std::vector<std::string> args = p.argv;
        for (std::string& s : args) cargv.push_back(s.data());
        cargv.push_back(nullptr);
        const pid_t pid = ::fork();
        if (pid < 0) {
            for (int fd : {sv[0], sv[1], ep[0], ep[1]}) ::close(fd);
            p.state = ext::PlaceInfo::State::failed;
            p.detail = std::string{"could not start it: "} + std::strerror(errno);
            return false;
        }
        if (pid == 0) {
            (void)::setsid();   // no controlling tty: ssh asks through askpass
            reset_signals();
            (void)::dup2(sv[1], 0);
            (void)::dup2(sv[1], 1);
            (void)::dup2(ep[1], 2);
            // every other descriptor this process has (ptys of other tabs,
            // links) is CLOEXEC; these three are not (dup2 clears it)
            ::execve(path.c_str(), cargv.data(), cenv.data());
            ::_exit(127);
        }
        ::close(sv[1]);
        ::close(ep[1]);
        (void)::fcntl(ep[0], F_SETFL, ::fcntl(ep[0], F_GETFL) | O_NONBLOCK);
        p.pid = pid;
        p.conn = ipc::Conn::resume(sv[0], {});
        p.err = ep[0];
        p.send(thp::Hello{.who = "hand", .caps = {"window=" + std::to_string(kWindow), "snap=vt"}});
        note("place " + p.name + ": reaching it (" + p.argv.front() + ", pid " + std::to_string(pid) + ")");
        return true;
#endif
    }

    /// Stop the command (if any): the link is gone. Tabs stay.
    void stop(Place& p) {
        p.conn = {};
        close_fd(p.err);
        p.greeted = false;
        for (RTab& t : p.tabs) t.attached = false;
#if !MAYAG_OS_WINDOWS
        if (p.pid > 0) {
            // its link just closed: ssh sends what was queued, sees the EOF and
            // goes; one that does not is ended (tick)
            leaving.push_back(Leaving{.pid = p.pid, .since = Clock::now()});
            p.pid = -1;
        }
#endif
    }

    /// The link dropped (or never came up).
    void drop(Place& p, const std::string& why) {
        const bool was_up = p.up();
        // what the command said last explains it best ("Permission denied")
        drain_err(p);
        const std::string said = last_line(p.errtail);
        stop(p);
        for (auto& [req, w] : p.opens) host.relay_opened(w.link, w.req, TabId::none, p.name + ": the link dropped");
        p.opens.clear();
        if (p.ever_up) {
            p.state = ext::PlaceInfo::State::retrying;
            const auto wait = std::min<std::chrono::milliseconds>(kBackoffMax, kBackoffMin * (1 << std::min(p.tries, 5)));
            ++p.tries;
            p.retry_at = Clock::now() + wait;
            p.detail = (said.empty() ? why : said) + " · again in " + std::to_string(wait.count() / 1000) + " s";
            if (was_up) note("place " + p.name + ": dropped (" + (said.empty() ? why : said) + ")");
        } else {
            p.state = ext::PlaceInfo::State::failed;
            p.detail = said.empty() ? why : said;
            note("place " + p.name + ": could not be reached (" + p.detail + ")");
        }
        host.relay_changed();
    }

    void drain_err(Place& p) {
#if !MAYAG_OS_WINDOWS
        if (p.err < 0) return;
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(p.err, buf, sizeof buf);
            if (n > 0) {
                p.errtail.append(buf, static_cast<std::size_t>(n));
                if (p.errtail.size() > kErrTail) p.errtail.erase(0, p.errtail.size() - kErrTail);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n == 0) close_fd(p.err);   // the command closed it (it is leaving)
            break;
        }
#else
        (void)p;
#endif
    }

    // ── dev's tabs here ────────────────────────────────────────────────────

    [[nodiscard]] static std::string label(const Place& p, const thp::TabInfo& i) { return i.place.empty() ? p.name : p.name + "/" + i.place; }

    /// A socket pair for a tab of dev's, its other end given to the keeper.
    RTab* adopt(Place& p, const thp::TabInfo& i) {
#if MAYAG_OS_WINDOWS
        (void)p;
        (void)i;
        return nullptr;
#else
        int sv[2] = {-1, -1};
        if (socket_pair(sv, true) != 0) {
            note("place " + p.name + ": no socket for a tab: " + std::strerror(errno));
            return nullptr;
        }
        const TabId local = host.relay_add(label(p, i), i, sv[1]);
        if (local == TabId::none) {
            ::close(sv[0]);
            return nullptr;
        }
        RTab t;
        t.local = local;
        t.remote = i.id;
        t.k = sv[0];
        t.cols = i.cols;
        t.rows = i.rows;
        t.title = i.title;
        t.cwd = i.cwd;
        t.program = i.program;
        p.tabs.push_back(std::move(t));
        return &p.tabs.back();
#endif
    }

    /// Show it on this link: resume from where we are, or a snapshot.
    void attach(Place& p, RTab& t) {
        if (t.attached || t.ended || !p.greeted) return;
        t.attached = true;
        t.mine = true;
        p.send(thp::Attach{.tab = TabId{t.remote}, .cols = t.cols, .rows = t.rows, .have = t.fresh ? thp::kNothing : t.rat,
                           .formats = {std::string{kVt}}});
    }

    /// Dev's output into the tab's socket, as far as it takes it now.
    void push(Place& p, RTab& t) {
#if !MAYAG_OS_WINDOWS
        while (!t.kq.empty() && t.k >= 0) {
            const ssize_t n = ::send(t.k, t.kq.data(), t.kq.size(), MSG_NOSIGNAL);
            if (n > 0) {
                t.kq.erase(0, static_cast<std::size_t>(n));
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            t.kq.clear();   // the keeper closed its end: nothing reads it any more
            break;
        }
#endif
        // keep dev's window open -- acks only as what it sent is truly taken
        if (t.attached && p.up() && t.written() - t.acked >= kAckEvery) {
            t.acked = t.written();
            p.send(thp::Ack{.tab = TabId{t.remote}, .upto = t.acked});
        }
        if (t.ended && t.kq.empty() && t.k >= 0) {
            close_fd(t.k);   // EOF after the last byte
            host.relay_ended(t.local, t.code);
        }
    }

    /// Keys from the keeper's end: to dev, when the link is up.
    void pull(Place& p, RTab& t) {
#if !MAYAG_OS_WINDOWS
        char buf[kInputChunk];
        for (;;) {
            const ssize_t n = ::recv(t.k, buf, sizeof buf, 0);
            if (n > 0) {
                // a key here for a tab another machine took meanwhile: whoever
                // types has it (§7.5) -- take it back, then the key
                if (!t.attached && !t.ended && p.up()) attach(p, t);
                if (t.attached && p.up()) p.send(thp::In{.tab = TabId{t.remote}, .data = {std::string{buf, static_cast<std::size_t>(n)}}});
                // else: dropped -- a late `rm` is worse than a lost one
                if (static_cast<std::size_t>(n) < sizeof buf) break;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n == 0) t.shut = true;   // its end is closed: stop waiting on ours
            break;   // EAGAIN, or EOF (forget() follows)
        }
#else
        (void)p;
        (void)t;
#endif
    }

    // ── dev's messages ─────────────────────────────────────────────────────

    void on(Place& p, const thp::Hello& h) {
        if (p.greeted) return;
        p.greeted = true;
        p.who = h.who.substr(0, 128);
        const std::string inst{h.cap("instance").value_or("")};
        if (!p.instance.empty() && !inst.empty() && inst != p.instance) {
            // dev's keeper is a new one (dev rebooted): the old tabs are gone,
            // and their ids mean nothing now (the new one may reuse them)
            for (RTab& t : p.tabs) {
                if (t.k >= 0) {
                    t.kq.clear();
                    close_fd(t.k);
                    host.relay_ended(t.local, -1);
                }
            }
            p.tabs.clear();
            p.ends.clear();
            note("place " + p.name + ": it restarted; its old tabs are gone");
        }
        p.instance = inst;
        p.state = ext::PlaceInfo::State::up;
        p.detail.clear();
        p.tries = 0;
        if (!p.ever_up) note("place " + p.name + ": up (" + p.who + ")");
        else note("place " + p.name + ": back");
        p.ever_up = true;
        for (const std::uint64_t id : p.ends) p.send(thp::End{.tab = TabId{id}});
        p.ends.clear();
        host.relay_changed();
    }

    void on(Place& p, const thp::Tabs& ts) {
        bool changed = false;
        for (const thp::TabInfo& i : ts.list) {
            RTab* t = p.remote(i.id);
            if (t == nullptr && i.state == thp::TabInfo::State::ended) continue;   // never ours: nothing to show
            if (t == nullptr) {
                t = adopt(p, i);
                changed = true;
                if (t == nullptr) continue;
            } else if (t->title != i.title || t->cwd != i.cwd || t->program != i.program) {
                t->title = i.title;
                t->cwd = i.cwd;
                t->program = i.program;
                host.relay_meta(t->local, i);
            }
            // ours (and free there): shown again; another machine's window's, or
            // never ours: listed, not taken -- a window here asks for it (want)
            if (t->mine && i.state != thp::TabInfo::State::shown) attach(p, *t);
            const bool elsewhere = i.state == thp::TabInfo::State::shown && !t->attached;
            if (elsewhere != t->far_shown) {
                t->far_shown = elsewhere;
                changed = true;
            }
        }
        // a tab dev no longer lists is gone there (it ended unseen)
        for (RTab& t : p.tabs) {
            if (t.ended) continue;
            const bool listed = std::ranges::any_of(ts.list, [&](const thp::TabInfo& i) { return i.id == t.remote; });
            if (!listed) {
                t.ended = true;
                push(p, t);
                changed = true;
            }
        }
        if (changed) host.relay_changed();
    }

    void on(Place& p, const thp::Opened& o) {
        const auto it = p.opens.find(o.req);
        if (it == p.opens.end()) return;
        const Place::Pending w = it->second;
        p.opens.erase(it);
        if (o.tab == TabId::none) {
            host.relay_opened(w.link, w.req, TabId::none, o.error.empty() ? "it could not be opened there" : o.error);
            return;
        }
        RTab* t = p.remote(static_cast<std::uint64_t>(o.tab));
        if (t == nullptr) {   // before dev's `tabs` names it: adopt it now
            t = adopt(p, thp::TabInfo{.id = static_cast<std::uint64_t>(o.tab), .cols = 80, .rows = 24});
            if (t == nullptr) {
                host.relay_opened(w.link, w.req, TabId::none, "no room for it here");
                return;
            }
            attach(p, *t);
            host.relay_changed();
        }
        host.relay_opened(w.link, w.req, t->local, {});
    }

    void on(Place& p, const thp::Snapshot& s) {
        RTab* t = p.remote(static_cast<std::uint64_t>(s.tab));
        if (t == nullptr || t->ended || s.format != kVt) return;
        if (!t->fresh) t->kq += kReset;   // mid-stream: what came before is replaced
        t->kq += s.data.data;
        t->fresh = false;
        t->rat = s.at;
        t->acked = s.at;   // dev counts its window from here
        push(p, *t);
    }
    void on(Place& p, const thp::Out& o) {
        RTab* t = p.remote(static_cast<std::uint64_t>(o.tab));
        if (t == nullptr || t->ended || !t->attached) return;
        if (t->kq.size() + o.data.data.size() > kQueueCap) {
            // dev sent past the window it was given: not a peer to keep
            drop(p, "it sent more than it was allowed");
            return;
        }
        t->fresh = false;
        t->rat += o.data.data.size();
        std::string_view rest{o.data.data};
#if !MAYAG_OS_WINDOWS
        // the common case -- nothing queued -- goes straight into the socket, no copy
        while (t->kq.empty() && !rest.empty() && t->k >= 0) {
            const ssize_t n = ::send(t->k, rest.data(), rest.size(), MSG_NOSIGNAL);
            if (n > 0) rest.remove_prefix(static_cast<std::size_t>(n));
            else if (n < 0 && errno == EINTR) continue;
            else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            else rest = {};   // the keeper closed its end
        }
#endif
        t->kq += rest;
        push(p, *t);
    }
    void on(Place& p, const thp::Ended& e) {
        RTab* t = p.remote(static_cast<std::uint64_t>(e.tab));
        if (t == nullptr || t->ended) return;
        t->ended = true;
        t->code = e.code;
        push(p, *t);
        host.relay_changed();
    }
    void on(Place& p, const thp::Meta& m) {
        RTab* t = p.remote(static_cast<std::uint64_t>(m.tab));
        if (t == nullptr) return;
        t->title = m.title;
        t->cwd = m.cwd;
        t->program = m.program;
        host.relay_meta(t->local, thp::TabInfo{.id = t->remote, .title = t->title, .cwd = t->cwd, .program = t->program,
                                               .cols = t->cols, .rows = t->rows});
    }
    void on(Place& p, const thp::Error& e) {
        if (e.tab == TabId::none) {
            note("place " + p.name + ": it says: " + e.text.substr(0, 200));
            return;
        }
        RTab* t = p.remote(static_cast<std::uint64_t>(e.tab));
        if (t == nullptr) return;
        if (e.code == 1) {   // no such tab: it is gone there
            t->ended = true;
            push(p, *t);
            host.relay_changed();
        } else if (e.code == 5) {   // another window there took it (another machine): it shows there now
            t->attached = false;
            t->mine = false;
            t->far_shown = true;
            host.relay_changed();
            note("place " + p.name + ": tab " + std::to_string(t->remote) + " taken by another window there");
        } else {
            note("place " + p.name + ": tab " + std::to_string(t->remote) + ": " + e.text.substr(0, 200));
        }
    }
    void on(Place& p, const thp::Bye&) { drop(p, "it said goodbye"); }
    template <class M>
    void on(Place&, const M&) {}   // sized, layout, channels, ports: not relayed (yet)

    void serve(Place& p) {
        scratch.clear();
        const int r = p.conn.read(scratch);
        if (r < 0) {
            drop(p, "the link closed");
            return;
        }
        p.in.feed(scratch);
        while (p.conn.ok()) {
            auto m = p.in.next();
            if (!m) break;
            if (!p.greeted && !std::holds_alternative<thp::Hello>(*m)) {
                drop(p, "it is not a THP host");
                return;
            }
            std::visit([&](const auto& msg) { on(p, msg); }, *m);
        }
        if (p.in.bad()) drop(p, "it is not speaking THP");
    }
};

// ═════════════════════════════════════════════════════════════════════════════

Relay::Relay(Host& host, std::string address, std::string exe)
    : p_(std::make_unique<Impl>(host, std::move(address), std::move(exe))) {}
Relay::~Relay() = default;

bool Relay::reach(const std::string& name, std::vector<std::string> argv, std::string* why) {
    const auto fail = [&](std::string w) {
        if (why != nullptr) *why = std::move(w);
        return false;
    };
    if (name.empty() || name.size() > 64 || name.find('/') != std::string::npos) return fail("not a place name");
    Place* p = p_->place(name);
    if (p == nullptr) {
        if (argv.empty()) return fail("no way to reach " + name + " is known");
        if (p_->places.size() >= kMaxPlaces) return fail("this keeper reaches " + std::to_string(kMaxPlaces) + " places already");
        p_->places.push_back(Place{});
        p = &p_->places.back();
        p->name = name;
    } else if (p->up() || (p->state == ext::PlaceInfo::State::connecting && p->conn.ok())) {
        if (!argv.empty()) p->argv = std::move(argv);   // the next time
        return true;
    }
    if (!argv.empty()) p->argv = std::move(argv);
    p->tries = 0;
    const bool ok = p_->start(*p);
    p_->host.relay_changed();
    return ok || fail(p->detail);
}

void Relay::leave(const std::string& name) {
    Place* p = p_->place(name);
    if (p == nullptr) return;
    if (p->greeted) p->send(thp::Bye{});
    (void)p->conn.flush();
    p_->stop(*p);
    for (RTab& t : p->tabs) {
        t.kq.clear();
        t.ended = true;
        close_fd(t.k);
        p_->host.relay_ended(t.local, -1);
    }
    std::erase_if(p_->places, [&](const Place& x) { return x.name == name; });
    p_->note("place " + name + ": left");
    p_->host.relay_changed();
}

void Relay::open(std::uint64_t link, const toe::thp::Open& o) {
    // "dev/pi": dev opens it at its place "pi"
    const auto slash = o.place.find('/');
    const std::string name = o.place.substr(0, slash);
    Place* p = p_->place(name);
    if (p == nullptr || !p->up()) {
        p_->host.relay_opened(link, o.req, TabId::none, p == nullptr ? name + " is not a place this keeper reaches" : name + " is not connected");
        return;
    }
    const std::uint32_t req = p->next_req++;
    p->opens[req] = Place::Pending{link, o.req};
    toe::thp::Open up = o;
    up.req = req;
    up.place = slash == std::string::npos ? std::string{} : o.place.substr(slash + 1);
    up.flags &= static_cast<std::uint8_t>(~toe::thp::Open::kEphemeral);   // ephemeral here: our link to dev is not the window's
    p->send(up);
}

bool Relay::owns(TabId tab) const { return p_->find(tab).second != nullptr; }

void Relay::want(TabId tab) {
    auto [p, t] = p_->find(tab);
    if (t != nullptr && !t->attached && !t->ended && p->up()) {
        p_->attach(*p, *t);
        const bool was = std::exchange(t->far_shown, false);
        t->mine = true;   // asked for here: shown again here after a drop too
        if (was) p_->host.relay_changed();
    }
}

bool Relay::elsewhere(TabId tab) const {
    const auto [p, t] = p_->find(tab);
    return t != nullptr && t->far_shown && !t->attached;
}

void Relay::resize(TabId tab, std::uint16_t cols, std::uint16_t rows, std::uint16_t px_w, std::uint16_t px_h) {
    auto [p, t] = p_->find(tab);
    if (t == nullptr) return;
    t->cols = cols;
    t->rows = rows;
    if (t->attached && p->up()) p->send(toe::thp::Size{.tab = TabId{t->remote}, .cols = cols, .rows = rows, .px_w = px_w, .px_h = px_h});
}

void Relay::end(TabId tab) {
    auto [p, t] = p_->find(tab);
    if (t == nullptr || t->ended) return;
    if (p->up()) p->send(toe::thp::End{.tab = TabId{t->remote}});
    else p->ends.push_back(t->remote);   // when the link is back
}

void Relay::forget(TabId tab) {
    for (Place& p : p_->places)
        std::erase_if(p.tabs, [&](RTab& t) {
            if (t.local != tab) return false;
            close_fd(t.k);
            if (t.attached && p.up() && !t.ended) p.send(toe::thp::Detach{.tab = TabId{t.remote}});
            return true;
        });
}

std::vector<ext::PlaceInfo> Relay::places() const {
    std::vector<ext::PlaceInfo> out;
    for (const Place& p : p_->places) {
        ext::PlaceInfo i{.name = p.name, .state = p.state, .detail = p.detail,
                         .tabs = static_cast<std::uint32_t>(std::ranges::count_if(p.tabs, [](const RTab& t) { return !t.ended; })),
                         .who = p.who};
        for (const RTab& t : p.tabs)
            if (t.far_shown && !t.attached && !t.ended) i.elsewhere.push_back(static_cast<std::uint64_t>(t.local));
        out.push_back(std::move(i));
    }
    return out;
}

std::size_t Relay::live() const {
    return static_cast<std::size_t>(std::ranges::count_if(p_->places, [](const Place& p) { return p.state != ext::PlaceInfo::State::failed; }));
}

void Relay::waits(std::vector<ipc::Wait>& ws, std::vector<std::uint64_t>& tags) {
    for (std::size_t i = 0; i < p_->places.size(); ++i) {
        Place& p = p_->places[i];
        if (p.conn.ok()) {
            ws.push_back({p.conn.readable(), false});
            tags.push_back(tag(Tag::link_in, i));
            if (const auto h = p.conn.writable(); h != -1) {
                ws.push_back({h, true});
                tags.push_back(tag(Tag::link_out, i));
            }
        }
        if (p.err >= 0) {
            ws.push_back({p.err, false});
            tags.push_back(tag(Tag::err_in, i));
        }
        for (std::size_t j = 0; j < p.tabs.size(); ++j) {
            const RTab& t = p.tabs[j];
            if (t.k < 0) continue;
            if (!t.shut) {
                ws.push_back({t.k, false});
                tags.push_back(tag(Tag::tab_in, i, j));
            }
            if (!t.kq.empty()) {
                ws.push_back({t.k, true});
                tags.push_back(tag(Tag::tab_out, i, j));
            }
        }
    }
}

void Relay::ready(std::uint64_t tg) {
    const auto kind = static_cast<Tag>(tg >> 56);
    const std::size_t i = (tg >> 32) & 0xffffff, j = tg & 0xffffffffu;
    if (i >= p_->places.size()) return;   // the lists changed this turn: next turn asks again
    Place& p = p_->places[i];
    switch (kind) {
        case Tag::link_in:
            if (p.conn.ok()) p_->serve(p);
            break;
        case Tag::link_out:
            if (p.conn.ok() && !p.conn.flush()) p_->drop(p, "the link broke");
            break;
        case Tag::err_in: p_->drain_err(p); break;
        case Tag::tab_in:
            if (j < p.tabs.size() && p.tabs[j].k >= 0) p_->pull(p, p.tabs[j]);
            break;
        case Tag::tab_out:
            if (j < p.tabs.size()) p_->push(p, p.tabs[j]);
            break;
    }
}

Relay::Clock::time_point Relay::due(Clock::time_point d) const {
    for (const Place& p : p_->places)
        if (p.state == ext::PlaceInfo::State::retrying && !p.conn.ok()) d = std::min(d, p.retry_at);
    if (!p_->leaving.empty()) d = std::min(d, Clock::now() + 50ms);
    return d;
}

void Relay::tick(Clock::time_point now) {
#if !MAYAG_OS_WINDOWS
    // commands that are leaving: reaped; a TERM, then a KILL, if they linger
    std::erase_if(p_->leaving, [&](Leaving& l) {
        const pid_t r = ::waitpid(l.pid, nullptr, WNOHANG);
        if (r == l.pid || (r < 0 && errno == ECHILD)) return true;
        if (l.stage == 0 && now - l.since >= kLeaveEof) {
            (void)::kill(l.pid, SIGTERM);
            l.stage = 1;
            l.since = now;
        } else if (l.stage == 1 && now - l.since >= kKillGrace) {
            (void)::kill(l.pid, SIGKILL);
            l.stage = 2;
        }
        return false;
    });
    // a command that exited on its own: its link is done (serve sees the
    // EOF too; this catches one that closed stdout but lingers)
    for (Place& p : p_->places)
        if (p.pid > 0) {
            int status = 0;
            if (::waitpid(p.pid, &status, WNOHANG) == p.pid) {
                p.pid = -1;
                if (p.conn.ok()) {
                    // what it wrote before going is still to be read
                    p_->serve(p);
                    if (p.conn.ok()) p_->drop(p, WIFEXITED(status) ? "it exited (" + std::to_string(WEXITSTATUS(status)) + ")" : "it was killed");
                }
            }
        }
#endif
    for (Place& p : p_->places)
        if (p.state == ext::PlaceInfo::State::retrying && !p.conn.ok() && now >= p.retry_at) {
            (void)p_->start(p);
            p_->host.relay_changed();
        }
}

// ── an in-place upgrade ─────────────────────────────────────────────────────

std::string Relay::save(std::vector<std::intptr_t>& carry) const {
    SavedRelay s;
    const auto now = Clock::now();
    for (const Place& p : p_->places) {
        SavedPlace sp;
        sp.name = p.name;
        sp.argv = p.argv;
        sp.state = static_cast<std::uint8_t>(p.state);
        sp.detail = p.detail;
        sp.who = p.who;
        sp.instance = p.instance;
#if !MAYAG_OS_WINDOWS
        sp.pid = p.pid;
#endif
        sp.fd = p.conn.native();
        sp.err = p.err;
        sp.unsent = std::string{p.conn.unsent()};
        sp.pending = std::string{p.in.pending()};
        sp.errtail = p.errtail;
        sp.greeted = p.greeted;
        sp.ever_up = p.ever_up;
        sp.tries = p.tries;
        sp.retry_ms = std::chrono::duration_cast<std::chrono::milliseconds>(p.retry_at - now).count();
        for (const RTab& t : p.tabs) {
            sp.tabs.push_back(SavedRTab{.local = static_cast<std::uint64_t>(t.local), .remote = t.remote, .k = t.k, .kq = t.kq,
                                        .rat = t.rat, .acked = t.acked, .fresh = t.fresh, .ended = t.ended, .code = t.code,
                                        .cols = t.cols, .rows = t.rows, .title = t.title, .cwd = t.cwd, .program = t.program});
            if (t.k >= 0) carry.push_back(t.k);
        }
        for (const auto& [req, w] : p.opens) sp.opens.emplace_back(req, (w.link << 32) | w.req);
        sp.next_req = p.next_req;
        sp.ends = p.ends;
        if (sp.fd >= 0) carry.push_back(sp.fd);
        if (sp.err >= 0) carry.push_back(sp.err);
        s.places.push_back(std::move(sp));
    }
#if !MAYAG_OS_WINDOWS
    for (const Leaving& l : p_->leaving) s.leaving.push_back(l.pid);
#endif
    std::string blob;
    toe::thp::wire::put_fields(blob, s);
    return blob;
}

bool Relay::verify(std::string_view blob, std::string* why) {
    const auto s = read_saved(blob, why);
    if (!s) return false;
#if !MAYAG_OS_WINDOWS
    const auto open_fd = [](std::int64_t f) { return f < 0 || ::fcntl(static_cast<int>(f), F_GETFD) >= 0; };
    for (const SavedPlace& p : s->places) {
        if (!open_fd(p.fd) || !open_fd(p.err)) {
            if (why != nullptr) *why = "place " + p.name + "'s link did not carry over";
            return false;
        }
        for (const SavedRTab& t : p.tabs)
            if (!open_fd(t.k)) {
                if (why != nullptr) *why = "place " + p.name + ": a tab's socket did not carry over";
                return false;
            }
    }
#endif
    return true;
}

bool Relay::restore(std::string_view blob, std::string* why) {
    auto s = read_saved(blob, why);
    if (!s) return false;
    const auto now = Clock::now();
    for (SavedPlace& sp : s->places) {
        Place p;
        p.name = std::move(sp.name);
        p.argv = std::move(sp.argv);
        p.state = static_cast<ext::PlaceInfo::State>(std::min<std::uint8_t>(sp.state, 3));
        p.detail = std::move(sp.detail);
        p.who = std::move(sp.who);
        p.instance = std::move(sp.instance);
#if !MAYAG_OS_WINDOWS
        p.pid = sp.pid;
#endif
        if (sp.fd >= 0) {
            (void)ipc::set_inherit(sp.fd, false);
            p.conn = ipc::Conn::resume(sp.fd, std::move(sp.unsent));
        }
        p.in.feed(sp.pending);
        p.err = static_cast<int>(sp.err);
        if (p.err >= 0) (void)ipc::set_inherit(p.err, false);
        p.errtail = std::move(sp.errtail);
        p.greeted = sp.greeted != 0;
        p.ever_up = sp.ever_up != 0;
        p.tries = sp.tries;
        p.retry_at = now + std::chrono::milliseconds(sp.retry_ms);
        for (SavedRTab& st : sp.tabs) {
            RTab t;
            t.local = TabId{st.local};
            t.remote = st.remote;
            t.k = static_cast<int>(st.k);
            if (t.k >= 0) (void)ipc::set_inherit(t.k, false);
            t.kq = std::move(st.kq);
            t.rat = st.rat;
            t.acked = st.acked;
            t.attached = p.greeted && !st.ended;   // still shown on the link that carried over
            t.mine = t.attached;
            t.fresh = st.fresh != 0;
            t.ended = st.ended != 0;
            t.code = st.code;
            t.cols = st.cols;
            t.rows = st.rows;
            t.title = std::move(st.title);
            t.cwd = std::move(st.cwd);
            t.program = std::move(st.program);
            p.tabs.push_back(std::move(t));
        }
        for (const auto& [req, w] : sp.opens)
            p.opens[static_cast<std::uint32_t>(req)] = Place::Pending{w >> 32, static_cast<std::uint32_t>(w & 0xffffffffu)};
        p.next_req = sp.next_req;
        p.ends = std::move(sp.ends);
        p_->places.push_back(std::move(p));
    }
#if !MAYAG_OS_WINDOWS
    for (const std::int32_t pid : s->leaving) p_->leaving.push_back(Leaving{.pid = pid, .since = now});
#endif
    return true;
}

// ═════════════════════════════════════════════════════════════════════════════
// askpass, the bridge, the recipe

bool is_askpass() {
    const char* a = std::getenv("HAND_ASKPASS");
    return a != nullptr && *a != '\0';
}

int askpass(int argc, char** argv) {
    const char* addr = std::getenv("HAND_ASKPASS");
    const char* place = std::getenv("HAND_ASKPASS_PLACE");
    if (addr == nullptr) return 1;
    const std::string text = argc > 1 ? argv[1] : "";
    ext::Asking kind = ext::Asking::secret;
    const std::string_view how = std::getenv("SSH_ASKPASS_PROMPT") != nullptr ? std::getenv("SSH_ASKPASS_PROMPT") : "";
    if (how == "confirm") kind = ext::Asking::confirm;
    else if (how == "none") kind = ext::Asking::notice;
    else if (text.find("(yes/no") != std::string::npos) kind = ext::Asking::confirm;   // a new host key: typed "yes"
    // else a secret: what ssh asks through askpass is a password, a
    // passphrase, a PIN or a one-time code -- never shown
    ipc::Conn c = ipc::Conn::connect(addr);
    if (!c.ok()) return 1;
    std::string out = thp::encode(thp::Hello{.who = "hand askpass", .caps = {std::string{ext::kCap}}});
    thp::encode_into(out, ext::Ask{.id = 1, .place = place != nullptr ? place : "", .text = text, .kind = kind});
    if (!c.send_all(out)) return 1;
    // a notice waits too: ssh ends this process when it is done showing it
    thp::Decoder<ext::Down> in;
    std::string buf;
    for (;;) {   // as long as it takes the user: ssh waits too
        while (auto m = in.next())
            if (const auto* a = std::get_if<ext::Answer>(&*m); a && a->id == 1) {
                if (a->cancel != 0) return 1;
                std::fwrite(a->text.data(), 1, a->text.size(), stdout);
                std::fputc('\n', stdout);
                std::fflush(stdout);
                return 0;
            }
        if (in.bad()) return 1;
        buf.clear();
        if (c.read_wait(buf, 60000) < 0) return 1;   // the keeper went: no answer
        in.feed(buf);
    }
}

int bridge(const std::string& address) {
#if MAYAG_OS_WINDOWS
    (void)address;
    std::fputs("hand keep --stdio: not on Windows yet\n", stderr);
    return 1;
#else
    std::signal(SIGPIPE, SIG_IGN);
    if (!ensure(address)) {
        std::fputs("hand keep --stdio: no keeper could be started\n", stderr);
        return 1;
    }
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    if (!c.ok()) {
        std::fputs("hand keep --stdio: the keeper is not answering\n", stderr);
        return 1;
    }
    for (const int fd : {0, 1}) (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    constexpr std::size_t kHigh = 4u << 20;   // backlog either way before we stop taking more
    std::string down;                          // keeper -> stdout, not yet written
    bool in_open = true;
    std::vector<char> buf(256u << 10);
    for (;;) {
        std::vector<ipc::Wait> ws;
        ws.push_back({in_open && c.queued() < kHigh ? 0 : -1, false});
        ws.push_back({down.size() < kHigh ? c.readable() : -1, false});
        ws.push_back({down.empty() ? -1 : 1, true});
        ws.push_back({c.writable(), true});
        std::vector<char> ready;
        ipc::wait_any(ws, -1, ready);
        if (ready[0]) {
            const ssize_t n = ::read(0, buf.data(), buf.size());
            if (n > 0) {
                if (!c.send(std::string_view{buf.data(), static_cast<std::size_t>(n)})) break;
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                in_open = false;   // ssh's side is done: what is queued still goes
            }
        }
        if (ready[1] && c.read(down) < 0) {
            // the keeper went: say what we have, then go
            while (!down.empty()) {
                const ssize_t n = ::write(1, down.data(), down.size());
                if (n > 0) down.erase(0, static_cast<std::size_t>(n));
                else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
                    pollfd pf{1, POLLOUT, 0};
                    (void)::poll(&pf, 1, 1000);
                } else break;
            }
            return 0;
        }
        if (!down.empty()) {
            const ssize_t n = ::write(1, down.data(), down.size());
            if (n > 0) down.erase(0, static_cast<std::size_t>(n));
            else if (n < 0 && errno != EAGAIN && errno != EINTR) return 0;   // ssh is gone
        }
        if (ready[3] && !c.flush()) return 0;
        if (!in_open && c.queued() == 0) return 0;   // all of ssh's bytes delivered; the keeper sees us go
    }
    return 0;
#endif
}

std::vector<std::string> ssh_recipe(const std::string& dest, const std::vector<std::string>& ssh_opts) {
    std::vector<std::string> argv{"ssh", "-T", "-o", "ServerAliveInterval=5", "-o", "ServerAliveCountMax=3",
                                  "-o", "ClearAllForwardings=yes", "-o", "ConnectTimeout=15"};
    argv.insert(argv.end(), ssh_opts.begin(), ssh_opts.end());
    argv.push_back(dest);
    argv.emplace_back("--");
    // a login shell for the user's PATH; hand is often in ~/.local/bin, which
    // not every profile adds (a real one did not), so it is added here too.
    // Not there at all: say so in words, not as "exec: hand: not found".
    argv.emplace_back("sh -lc 'PATH=\"$PATH:$HOME/.local/bin:$HOME/bin\"; "
                      "command -v hand >/dev/null || { echo \"hand is not installed there\" >&2; exit 127; }; "
                      "exec hand keep --stdio'");
    return argv;
}

}  // namespace hand::keep

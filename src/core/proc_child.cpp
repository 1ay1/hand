// hand::proc — a program run, and one talked to. One implementation: the
// child, its pipes and the wait are jaal's, through <mayag/core/os.hpp>.

#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>
#include <hand/core/pty.hpp>

#include <mayag/core/os.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace hand {

void spawn_detached(const std::vector<std::string>& argv) {
    mayag::os::process_spec spec;
    spec.argv      = argv;
    spec.stdout_to = spec.stderr_to = mayag::os::stream_to::null;
    (void)mayag::os::start_detached(spec);
}

}  // namespace hand

namespace hand::proc {

namespace os = mayag::os;

/// A child with its stdio piped, and the reactor whoever talks to it waits on.
struct Talk {
    os::Process process;
    os::Reactor reactor;
    os::Reactor::registration in{}, out{}, err{};   // (dropped before the pipes they watch)
    bool in_open = false, out_open = false, err_open = false;
    bool full = false;   // the child's stdin takes no more: `in` waits for room

    enum Token : std::uint64_t { kIn, kOut, kErr, kExit };

    static std::unique_ptr<Talk> start(const std::vector<std::string>& argv, bool speak) {
        if (argv.empty()) return nullptr;
        os::process_spec spec;
        spec.argv       = argv;
        spec.stdin_from = speak ? os::stream_to::pipe : os::stream_to::null;
        spec.outlives   = true;   // what it leaves in the background goes on (ssh's shared connection)
        auto p = os::Process::spawn(spec);
        if (!p) return nullptr;
        auto t = os::Reactor::create();
        if (t) {
            auto o = t->watch(p->stdout_handle()->get(), os::interest::read, kOut);
            auto e = t->watch(p->stderr_handle()->get(), os::interest::read, kErr);
            if (o && e)
                return std::unique_ptr<Talk>{new Talk{.process = std::move(*p), .reactor = std::move(*t), .out = std::move(*o),
                                                      .err = std::move(*e), .in_open = speak, .out_open = true, .err_open = true}};
        }
        (void)p->stop(os::stop_mode::forceful, os::stop_scope::leader);   // nobody could hear it
        return nullptr;
    }

    /// What fits of `s` from `put` on. False when the child reads no more.
    bool say(std::string_view s, std::size_t& put) {
        while (put < s.size()) {
            const auto h = process.stdin_handle();
            if (!h) return false;
            const auto n = os::write_some_to(*h, s.data() + put, s.size() - put);
            if (n) { put += *n; continue; }
            if (n.error().code != std::errc::operation_would_block) return false;
            if (full) return true;
            auto w = reactor.watch(h->get(), os::interest::write, kIn);
            if (!w) return false;
            in = std::move(*w);
            full = true;
            return true;
        }
        said();
        return true;
    }
    /// Nothing more to say for now: its room is not waited for.
    void said() { in = {}; full = false; }
    /// The end of what it reads.
    void hang_up() {
        said();
        process.close_stdin();
        in_open = false;
    }

    /// Wait until something happens, and take what came of it (of stderr, up
    /// to `err_max` in all). False when `by` has passed.
    bool turn(Deadline by, std::string& o, std::string& e, std::size_t err_max = std::numeric_limits<std::size_t>::max()) {
        const auto left = by - Clock::now();
        if (left <= left.zero()) return false;
        const auto w = reactor.wait(left);
        if (!w) return false;
        for (std::size_t i = 0; i < w->count; ++i) {
            const auto what = w->ready[i].token;
            if (what == kOut && !take(process.stdout_handle(), o, std::numeric_limits<std::size_t>::max())) { out = {}; out_open = false; }
            if (what == kErr && !take(process.stderr_handle(), e, err_max)) { err = {}; err_open = false; }
        }
        return true;
    }

    /// How it ended, by `by`; a child still there then is killed (`killed`).
    os::exit_status end(Deadline by, bool& killed) {
        if (in_open) hang_up();
        out = {};
        err = {};
        const auto gone = reactor.watch(process.exit_handle().get(), os::interest::read, kExit);
        killed = false;
        for (;;) {
            if (const auto st = process.reap()) return *st;
            else if (st.error().code != std::errc::operation_would_block) return {.code = -1};
            const auto left = by - Clock::now();
            if (gone && left > left.zero() && reactor.wait(left)) continue;
            if (killed) return {.code = -1};   // not even that ended it (the kernel holds it)
            killed = true;
            (void)process.stop(os::stop_mode::forceful, os::stop_scope::leader);
            by = Clock::now() + std::chrono::seconds(2);
        }
    }

  private:
    /// What is there now, onto `into` (past `max` it is dropped). False at its end.
    static bool take(std::optional<os::borrowed_handle> from, std::string& into, std::size_t max) {
        char b[65536];
        const auto n = os::read_some_from(*from, b, sizeof b);
        if (!n) return n.error().code == std::errc::operation_would_block;
        if (into.size() < max) into.append(b, *n);
        return *n > 0;
    }
};

Result run(const std::vector<std::string>& argv, std::string_view in, int timeout_ms) {
    Result r;
    const Deadline by = Clock::now() + std::chrono::milliseconds(timeout_ms < 0 ? 1 << 30 : timeout_ms);
    const auto t = Talk::start(argv, !in.empty());
    if (!t) { r.code = 127; return r; }   // what a shell says of a program that is not there
    r.started = true;
    std::size_t put = 0;
    while (t->out_open || t->err_open) {
        // (a child that leaves before it has read it all is no failure of ours: its own words say why)
        if (t->in_open && (!t->say(in, put) || put == in.size())) t->hang_up();
        if (!t->turn(by, r.out, r.err)) { r.timed_out = true; break; }
    }
    bool killed = false;
    const auto st = t->end(r.timed_out ? Clock::now() : by, killed);
    r.timed_out = r.timed_out || killed;
    r.code = st.how == os::exit_status::kind::signalled ? 128 + st.code : st.code;
    return r;
}

// ── Channel ──────────────────────────────────────────────────────────────

namespace {
constexpr std::size_t kErrKept = 65536;   // of a channel's stderr: the reason, not a log
}  // namespace

Channel::Channel() = default;

std::unique_ptr<Channel> Channel::open(const std::vector<std::string>& argv) {
    // Without ssh's shared connections a kept channel buys little: callers run() instead.
    if (!plat::ssh_can_share()) return nullptr;
    auto t = Talk::start(argv, true);
    if (!t) return nullptr;
    std::unique_ptr<Channel> c{new Channel};
    c->talk_ = std::move(t);
    c->used = Clock::now();
    return c;
}

Channel::~Channel() {
    // stdin closed: a remote `sh -s` exits and ssh with it. Give it a moment
    // (a clean exit leaves the shared master tidy), then insist.
    bool killed = false;
    if (talk_) (void)talk_->end(Clock::now() + std::chrono::milliseconds(20), killed);
}

bool Channel::write(std::string_view s, Deadline by) {
    if (broken_) return false;
    // A child slow to read (a big save) is waited for, and heard meanwhile:
    // one stuck on a full pipe of its own would never read ours.
    for (std::size_t put = 0;;) {
        if (!talk_->say(s, put)) break;   // the child is gone
        if (put == s.size()) return true;
        if (!talk_->turn(by, buf_, err_, kErrKept)) break;
    }
    talk_->said();
    broken_ = true;
    return false;
}

bool Channel::fill(Deadline by) {
    for (const auto had = buf_.size(); buf_.size() == had;)
        if (!talk_->out_open || !talk_->turn(by, buf_, err_, kErrKept)) {
            broken_ = true;   // the child exited, or timed out: out of step from here on
            return false;
        }
    return true;
}

bool Channel::read_line(std::string& line, Deadline by) {
    if (broken_) return false;
    for (std::size_t from = 0;;) {
        if (const auto nl = buf_.find('\n', from); nl != std::string::npos) {
            line.assign(buf_, 0, nl);
            buf_.erase(0, nl + 1);
            return true;
        }
        from = buf_.size();
        if (!fill(by)) return false;
    }
}

bool Channel::read_exact(std::size_t n, std::string& out, Deadline by) {
    if (broken_) return false;
    while (buf_.size() < n)
        if (!fill(by)) return false;
    out.append(buf_, 0, n);
    buf_.erase(0, n);
    return true;
}

bool Channel::read_until(std::string_view marker, std::string& out, Deadline by) {
    if (broken_ || marker.empty()) return false;
    for (std::size_t from = 0;;) {
        if (const auto at = buf_.find(marker, from); at != std::string::npos) {
            out.append(buf_, 0, at);
            buf_.erase(0, at + marker.size());
            return true;
        }
        // only the tail that could still start the marker is searched again
        from = buf_.size() >= marker.size() ? buf_.size() - marker.size() + 1 : 0;
        if (!fill(by)) return false;
    }
}

}  // namespace hand::proc

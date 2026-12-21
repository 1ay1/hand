// hand::keep — the keeper, a THP host (include/hand/core/keep.hpp).

#include <hand/core/keep.hpp>

#include <hand/core/ipc.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/pty.hpp>
#include <hand/core/ring.hpp>

#include <toe/term/pack.hpp>
#include <toe/term/update.hpp>
#include <toe/thp/thp.hpp>

#include <mayag/core/target.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

namespace hand::keep {

namespace {

using namespace toe::thp;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kPack = "x-toe-pack-1";
constexpr std::size_t kChunk = 64u << 10;        ///< one `out` frame at most
constexpr std::size_t kQueued = 256u << 10;      ///< a link's socket backlog before we stop feeding it
constexpr std::uint64_t kWindow = 1u << 20;      ///< §7 default flow window
constexpr auto kProbe = std::chrono::milliseconds(1000);

using LinkId = std::uint64_t;

/// One tab: a program on a pty, the output it has made, and what covers it.
struct Tab {
    TabId id{};
    std::unique_ptr<Pty> pty;
    bool alive = true;
    std::int32_t code = 0;
    std::uint16_t cols = 80, rows = 24;
    std::string program, title, cwd;
    // output: the shared ring holds [ring.first(), ring.end()); the keeper
    // vouches for [base, end) -- `base` moves only once what leaves is covered
    Ring ring;
    std::uint64_t base = 0;
    // handed off (THP §2.3): this link's window reads the pty and fills the ring
    std::optional<LinkId> handed;
    // the checkpoint: the screen at offset `at`, as a pack -- or this
    // keeper's own model of it (made only when uncovered output must leave)
    std::uint64_t at = 0;
    std::string pack;
    std::optional<toe::term::Model> model;
    // ephemeral: ended when the link that opened it goes, unless claimed
    std::optional<LinkId> ephemeral_of;

    [[nodiscard]] std::uint64_t end() const noexcept { return ring.end(); }
    /// The ring from `from`, at most n bytes ("" if it is gone).
    [[nodiscard]] std::string since(std::uint64_t from, std::size_t n) const {
        std::string out;
        (void)ring.copy(from, std::min<std::uint64_t>(end(), from + n), out);
        return out;
    }
    /// What the keeper can still replay from: the window may have lapped `base`.
    [[nodiscard]] std::uint64_t held() const noexcept { return std::max(base, ring.first()); }
};

/// A tab as one link shows it.
struct Shown {
    TabId tab{};
    std::uint64_t sent = 0;    ///< the next offset this link gets
    std::uint64_t acked = 0;   ///< what it has processed
    bool handed = false;       ///< it reads the pty itself: nothing to send
};

struct Link {
    LinkId id = 0;
    ipc::Conn conn;
    Decoder<Up> in;
    bool greeted = false;
    bool closed = false;
    bool quiet = false;   ///< a handoff link: told only what it asks (nobody reads it between asks)
    std::string who;
    std::uint64_t window = kWindow;
    std::vector<Shown> shown;

    [[nodiscard]] Shown* showing(TabId t) {
        for (Shown& s : shown)
            if (s.tab == t) return &s;
        return nullptr;
    }
    template <Message M>
    void send(const M& m) {
        if (!closed && !conn.send(encode(m))) closed = true;
    }
};

}  // namespace

struct Keeper::Impl {
    Options opt;
    ipc::Listener listener;
    std::vector<Link> links;
    std::vector<Tab> tabs;
    std::map<std::string, std::string> layouts;   ///< by the terminal's `who`
    std::uint64_t next_tab = 1;
    LinkId next_link = 1;
    Clock::time_point idle_since = Clock::now();
    Clock::time_point probe_at = Clock::now() + kProbe;
    std::string scratch;

    explicit Impl(Options o) : opt(std::move(o)) {
        if (opt.address.empty()) opt.address = ipc::keep_address();
        listener = ipc::Listener::listen(opt.address);
    }

    Tab* tab(TabId id) {
        for (Tab& t : tabs)
            if (t.id == id) return &t;
        return nullptr;
    }

    // ── what links are told ────────────────────────────────────────────────

    [[nodiscard]] Tabs listing() const {
        Tabs out;
        for (const Tab& t : tabs) {
            bool shown = false;
            for (const Link& l : links) shown = shown || std::ranges::any_of(l.shown, [&](const Shown& s) { return s.tab == t.id; });
            out.list.push_back(TabInfo{.id = static_cast<std::uint64_t>(t.id), .title = t.title, .cwd = t.cwd,
                                       .program = t.program, .cols = t.cols, .rows = t.rows,
                                       .state = !t.alive ? TabInfo::State::ended
                                                : shown  ? TabInfo::State::shown
                                                         : TabInfo::State::free,
                                       .at = t.end()});
        }
        return out;
    }
    void announce() {
        const Tabs now = listing();
        for (Link& l : links)
            if (l.greeted && !l.quiet) l.send(now);
    }

    // ── a tab's output ─────────────────────────────────────────────────────

    /// Fold [t.at, upto) into the keeper's own model: the checkpoint moves
    /// to `upto`. Only for output nobody else covered.
    static void cover(Tab& t, std::uint64_t upto) {
        if (upto <= t.at) return;
        if (!t.model) {
            t.model.emplace(toe::term::Config{}, toe::Extent{t.cols, t.rows});
            if (!t.pack.empty()) (void)toe::term::unpack(*t.model, t.pack);
            t.pack.clear();
        }
        // a window that read for long without a checkpoint may have lapped
        // `at`: the screen then continues from what is left (rarely exact,
        // and the program's next redraw makes it so)
        const std::uint64_t from = std::max(t.at, t.ring.first());
        if (from < upto) (void)toe::term::feed_output(*t.model, t.since(from, static_cast<std::size_t>(upto - from)));
        t.at = upto;
    }

    /// Make room in a full ring. Output a link has not been sent yet stays
    /// (the pty waits instead: the throttle a terminal always was); what
    /// leaves is first covered. False: nothing could leave.
    bool make_room(Tab& t) {
        std::uint64_t keep_from = t.end();
        for (const Link& l : links)
            for (const Shown& s : l.shown)
                if (s.tab == t.id && !s.handed) keep_from = std::min(keep_from, s.sent);
        const std::uint64_t base = t.held();
        const std::uint64_t want = base + std::max<std::size_t>(t.ring.cap() / 4, kChunk);
        const std::uint64_t to = std::min(keep_from, want);
        if (to <= base) return false;
        cover(t, to);
        t.base = to;
        return true;
    }

    [[nodiscard]] bool may_read(Tab& t) {
        if (!t.alive || !t.pty || t.handed) return false;
        return t.end() - t.held() < t.ring.cap() || make_room(t);
    }

    void read(Tab& t) {
        // the wait list was made before this turn's messages: an `end` served
        // earlier in the turn may have taken this pty since (or handed it on)
        if (!t.alive || !t.pty || t.handed) return;
        scratch.clear();
        const bool alive = pty_read(t.pty->fd(), scratch, 0);
        t.ring.append(scratch);
        if (!alive) ended(t);
    }

    void ended(Tab& t) {
        t.alive = false;
        int code = -1;
        for (int i = 0; i < 20 && code < 0; ++i) {   // bounded: ~200 ms at worst
            code = t.pty->reap();
            if (code < 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        t.code = std::max(code, 0);
        // ended reaches a link after the last of the output (pump sends it)
    }

    // ── one link's messages ────────────────────────────────────────────────

    void on(Link& l, const Hello& h) {
        l.greeted = true;
        l.who = h.who;
        if (const auto w = h.cap("window")) l.window = std::max<std::uint64_t>(std::strtoull(std::string{*w}.c_str(), nullptr, 10), kChunk);
        l.send(Hello{.who = opt.who, .place = opt.place,
                     .caps = {"checkpoint", "layout", "handoff=" + std::string{pty_kind()}, "snap=" + std::string{kPack}, "max=" + std::to_string(kMaxFrame)}});
        l.send(listing());
        for (const auto& [who, blob] : layouts) l.send(Layout{.who = who, .data = {blob}});
    }

    void on(Link& l, const Open& o) {
        PtySpec spec;
        spec.cols = o.cols;
        spec.rows = o.rows;
        spec.cwd = o.cwd;
        spec.env = o.env;
        if (!o.argv.empty()) {
            spec.shell = o.argv.front();
            spec.args.assign(o.argv.begin() + 1, o.argv.end());
        }
        auto pty = std::make_unique<Pty>(spec);
        Ring ring = pty->ok() ? Ring::make(opt.ring) : Ring{};
        if (!pty->ok() || !ring.ok()) {
            l.send(Opened{.req = o.req, .error = "could not start " + (spec.shell.empty() ? std::string{"a shell"} : spec.shell)});
            return;
        }
        Tab t;
        t.id = TabId{next_tab++};
        t.pty = std::move(pty);
        t.ring = std::move(ring);
        t.cols = o.cols;
        t.rows = o.rows;
        t.cwd = o.cwd;
        if (o.flags & Open::kEphemeral) t.ephemeral_of = l.id;
        const TabId id = t.id;
        tabs.push_back(std::move(t));
        l.send(Opened{.tab = id, .req = o.req});
        announce();
    }

    void on(Link& l, const Attach& a) {
        Tab* t = tab(a.tab);
        if (t == nullptr) {
            l.send(Error{.tab = a.tab, .code = 1, .text = "no such tab"});
            return;
        }
        // one window shows a tab at a time (§8: the newest takes the size).
        // A pty handed to a window is that window's until it lets go: two
        // readers would split the output between them.
        if (t->handed && *t->handed != l.id) {
            l.send(Error{.tab = a.tab, .code = 3, .text = "the tab is open in another window"});
            return;
        }
        for (Link& other : links) std::erase_if(other.shown, [&](const Shown& s) { return s.tab == a.tab; });
        t->handed.reset();
        if (a.cols > 0 && a.rows > 0) resize(*t, a.cols, a.rows);
        // §6: resume where the window is, if the ring still holds it
        std::uint64_t from = 0;
        if (a.have != kNothing && a.have >= t->held() && a.have <= t->end()) {
            from = a.have;
        } else if (t->at == 0 && t->pack.empty() && !t->model && t->held() == 0) {
            from = 0;   // nothing to rebuild: all of it is here
        } else {
            const bool packs = std::ranges::find(a.formats, std::string{kPack}) != a.formats.end();
            if (!packs) {   // phase 1 speaks packs; `vt` painting comes with the remote phase
                l.send(Error{.tab = a.tab, .code = 2, .text = "snapshot format: x-toe-pack-1 only"});
                return;
            }
            if (t->at < t->held()) cover(*t, t->held());   // the checkpoint must reach the ring
            l.send(Snapshot{.tab = a.tab, .at = t->at, .format = std::string{kPack}, .cols = t->cols, .rows = t->rows,
                            .data = {t->model ? toe::term::pack(*t->model) : t->pack}});
            from = t->at;
        }
        if ((a.flags & Attach::kHandoff) && handoff(l, *t, from)) {
            l.shown.push_back(Shown{.tab = a.tab, .sent = t->end(), .acked = t->end(), .handed = true});
            l.quiet = true;
        } else {
            l.shown.push_back(Shown{.tab = a.tab, .sent = from, .acked = from});
        }
        announce();
    }

    /// §2.3: give the window the pty and the ring. The keeper stops reading
    /// first (and keeps what its last read took), so every byte is the
    /// ring's before the window reads the next.
    bool handoff(Link& l, Tab& t, std::uint64_t from) {
        if (!t.pty || !t.alive) return false;
        std::vector<std::intptr_t> hs = pty_handles(t.pty->fd());
        if (hs.empty()) return false;
        scratch.clear();
        pty_pause(t.pty->fd(), scratch);
        t.ring.append(scratch);
        hs.push_back(t.ring.handle());
        std::vector<std::uint64_t> names = l.conn.give(hs);
        if (names.size() != hs.size()) return false;
        t.handed = l.id;
        l.send(Handoff{.tab = t.id, .kind = pty_kind(), .from = from, .at = t.end(), .ring = t.ring.cap(),
                       .pid = static_cast<std::uint32_t>(t.pty->pid()), .handles = std::move(names)});
        return true;
    }

    /// The window a tab was handed to let go (detach, or its link ended):
    /// the keeper reads again, from wherever the window's tee left the ring.
    static void take_back(Tab& t) {
        t.handed.reset();
        t.base = t.held();
    }

    void resize(Tab& t, std::uint16_t cols, std::uint16_t rows) {
        if (cols == t.cols && rows == t.rows) return;
        t.cols = cols;
        t.rows = rows;
        if (t.pty && t.alive) t.pty->resize(cols, rows);
        if (t.model) toe::term::resize(*t.model, toe::Extent{cols, rows});
    }

    void on(Link& l, const In& i) {
        if (l.showing(i.tab) == nullptr) return;   // §5.1: only a shown tab takes input
        if (Tab* t = tab(i.tab); t && t->alive) t->pty->write(i.data.data);
    }
    void on(Link& l, const Size& s) {
        if (l.showing(s.tab) == nullptr) return;
        if (Tab* t = tab(s.tab); t && s.cols > 0 && s.rows > 0) resize(*t, s.cols, s.rows);
    }
    void on(Link& l, const Ack& a) {
        if (Shown* s = l.showing(a.tab)) s->acked = std::clamp(a.upto, s->acked, s->sent);
    }
    void on(Link& l, const Checkpoint& c) {
        Tab* t = tab(c.tab);
        if (t == nullptr || l.showing(c.tab) == nullptr || c.format != kPack) return;
        // a newer screen than the one kept, at an offset the ring can continue from
        if (c.at < t->at || c.at < t->held() || c.at > t->end()) return;
        t->pack = c.data.data;
        t->at = c.at;
        t->model.reset();   // the window's covers it now: the keeper's own model goes
    }
    void on(Link& l, const Detach& d) {
        if (Tab* t = tab(d.tab); t && t->handed == l.id) take_back(*t);
        std::erase_if(l.shown, [&](const Shown& s) { return s.tab == d.tab; });
        announce();
    }
    void on(Link&, const End& e) {
        // Pty's destructor hangs up (POSIX: SIGHUP; ConPTY: input closed), and
        // kills what does not go within a moment: `how` only matters to a
        // host that can hang up without killing, which a pty destructor cannot.
        if (Tab* t = tab(e.tab); t && t->alive && t->pty) {
            t->pty.reset();
            t->alive = false;
            t->handed.reset();
            t->code = -1;
        }
    }
    void on(Link&, const Layout& lay) { layouts[lay.who] = lay.data.data; }
    void on(Link& l, const Claim& c) {
        if (Tab* t = tab(c.tab); t && t->ephemeral_of == l.id) t->ephemeral_of.reset();
    }
    void on(Link& l, const Bye&) { l.closed = true; }
    void on(Link&, const Error&) {}
    // channels (§13) come with the remote phase: refused, not ignored
    void on(Link& l, const Listen& m) { l.send(Listening{.lid = m.lid, .error = "channels: not yet"}); }
    void on(Link& l, const Connect& m) { l.send(Connected{.chan = m.chan, .error = "channels: not yet"}); }
    void on(Link&, const Connected&) {}
    void on(Link&, const Data&) {}
    void on(Link&, const Credit&) {}
    void on(Link&, const Shut&) {}

    void serve(Link& l) {
        scratch.clear();
        const int r = l.conn.read(scratch);
        if (r < 0) {
            l.closed = true;
            return;
        }
        l.in.feed(scratch);
        while (auto m = l.in.next()) {
            // §4.1: hello first, nothing before it
            if (!l.greeted && !std::holds_alternative<Hello>(*m)) {
                l.closed = true;
                return;
            }
            std::visit([&](const auto& msg) { on(l, msg); }, *m);
        }
        if (l.in.bad()) l.closed = true;
    }

    // ── output to the links ────────────────────────────────────────────────

    void pump(Link& l) {
        for (Shown& s : l.shown) {
            Tab* t = tab(s.tab);
            if (t == nullptr || s.handed) continue;
            while (s.sent < t->end() && s.sent - s.acked < l.window && l.conn.queued() < kQueued && !l.closed) {
                const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(t->end() - s.sent, kChunk));
                l.send(Out{.tab = s.tab, .data = {t->since(s.sent, n)}});
                s.sent += n;
            }
        }
        // a finished tab says so after its last byte
        std::erase_if(l.shown, [&](const Shown& s) {
            const Tab* t = tab(s.tab);
            if (t == nullptr) return true;
            if (t->alive || (!s.handed && s.sent < t->end())) return false;
            l.send(Ended{.tab = s.tab, .code = t->code});
            return true;
        });
    }

    void reap_links() {
        bool changed = false;
        for (Link& l : links) {
            if (!l.closed) continue;
            changed = true;
            // a window that went without a word (closed, crashed, updated):
            // what was handed to it comes back, the program lives on
            for (Tab& t : tabs)
                if (t.handed == l.id) take_back(t);
            // ephemeral tabs (spare shells) go with the link that opened them
            for (Tab& t : tabs)
                if (t.ephemeral_of == l.id && t.alive) {
                    t.pty.reset();
                    t.handed.reset();
                    t.alive = false;
                }
        }
        std::erase_if(links, [](const Link& l) { return l.closed; });
        // an ended tab nobody shows has nothing left to say
        const auto before = tabs.size();
        std::erase_if(tabs, [&](const Tab& t) {
            if (t.alive) return false;
            for (const Link& l : links)
                if (std::ranges::any_of(l.shown, [&](const Shown& s) { return s.tab == t.id; })) return false;
            return true;
        });
        if (changed || tabs.size() != before) announce();
    }

    void probe() {
        for (Tab& t : tabs) {
            if (!t.alive || !t.pty) continue;
            if (t.handed) {   // nobody here reads its EOF: ask whether it is still there
                if (const int c = t.pty->reap(); c >= 0) {
                    t.alive = false;
                    t.code = c;
                    continue;
                }
            }
            const pid_t pg = pty_foreground(t.pty->fd());
            std::string name = pg > 0 ? proc_name(pg) : std::string{};
            if (name == t.program) continue;
            t.program = std::move(name);
            for (Link& l : links)
                if (l.showing(t.id) && !l.quiet) l.send(Meta{.tab = t.id, .title = t.title, .cwd = t.cwd, .program = t.program});
        }
    }

    // ── the loop ───────────────────────────────────────────────────────────

    bool step(int timeout_ms) {
        // what to wait on, and who each entry belongs to
        std::vector<ipc::Wait> ws;
        enum class Kind : std::uint8_t { accept, link_in, link_out, pty };
        std::vector<std::pair<Kind, std::size_t>> who;
        ws.push_back({listener.acceptable(), false});
        who.emplace_back(Kind::accept, 0);
        for (std::size_t i = 0; i < links.size(); ++i) {
            ws.push_back({links[i].conn.readable(), false});
            who.emplace_back(Kind::link_in, i);
            if (const auto h = links[i].conn.writable(); h != -1) {
                ws.push_back({h, true});
                who.emplace_back(Kind::link_out, i);
            }
        }
        for (std::size_t i = 0; i < tabs.size(); ++i)
            if (may_read(tabs[i])) {
                ws.push_back({pty_handle(tabs[i].pty->fd()), false});
                who.emplace_back(Kind::pty, i);
            }
        const auto now = Clock::now();
        const int until_probe = static_cast<int>(std::max<std::int64_t>(
            0, std::chrono::duration_cast<std::chrono::milliseconds>(probe_at - now).count()));
        std::vector<char> ready;
        ipc::wait_any(ws, timeout_ms < 0 ? until_probe : std::min(timeout_ms, until_probe), ready);

        for (std::size_t k = 0; k < ws.size(); ++k) {
            if (!ready[k]) continue;
            const auto [kind, i] = who[k];
            switch (kind) {
                case Kind::accept:
                    while (auto c = listener.accept()) {
                        Link l;
                        l.id = next_link++;
                        l.conn = std::move(*c);
                        links.push_back(std::move(l));
                    }
                    break;
                case Kind::link_in: serve(links[i]); break;
                case Kind::link_out:
                    if (!links[i].conn.flush()) links[i].closed = true;
                    break;
                case Kind::pty: read(tabs[i]); break;
            }
        }
        // a pty a link-less ring had stopped reading may have room again;
        // ended tabs (pty_read said EOF) are done either way
        for (Link& l : links) pump(l);
        reap_links();
        if (Clock::now() >= probe_at) {
            probe();
            probe_at = Clock::now() + kProbe;
        }
        if (!tabs.empty() || !links.empty()) idle_since = Clock::now();
        return opt.linger_ms < 0 ||
               std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - idle_since).count() < opt.linger_ms;
    }
};

Keeper::Keeper(Options o) : p_(std::make_unique<Impl>(std::move(o))) {}
Keeper::~Keeper() = default;
bool Keeper::ok() const noexcept { return p_->listener.ok(); }
bool Keeper::step(int timeout_ms) { return p_->step(timeout_ms); }
std::size_t Keeper::tabs() const noexcept { return p_->tabs.size(); }
std::size_t Keeper::links() const noexcept { return p_->links.size(); }

int Keeper::run() {
    if (!ok()) return 1;
    while (step(-1)) {}
    return 0;
}

int main(int argc, char** argv) {
    Options o;
    for (int i = 0; i < argc; ++i) {
        const std::string_view a{argv[i]};
        if (a == "--address" && i + 1 < argc) o.address = argv[++i];
        else if (a == "--linger" && i + 1 < argc) o.linger_ms = std::atoi(argv[++i]);
    }
#if !MAYAG_OS_WINDOWS
    std::signal(SIGPIPE, SIG_IGN);   // a window that vanished mid-write is a closed link, not a death
    std::signal(SIGHUP, SIG_IGN);
#endif
    Keeper k{std::move(o)};
    if (!k.ok()) return 0;   // another keeper serves this user: nothing to do
    return k.run();
}

bool ensure(const std::string& address) {
    const std::string addr = address.empty() ? ipc::keep_address() : address;
    if (addr.empty()) return false;
    if (ipc::Conn::connect(addr).ok()) return true;
    std::vector<std::string> argv{self_exe(), "keep"};
    if (!address.empty()) {
        argv.emplace_back("--address");
        argv.push_back(address);
    }
    spawn_detached(argv);
    for (int i = 0; i < 100; ++i) {   // up in ~10 ms; give it 2 s on a loaded machine
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (ipc::Conn::connect(addr).ok()) return true;
    }
    return false;
}

}  // namespace hand::keep

// hand::kept — a window's side of keeper tabs (include/hand/core/kept.hpp).

#include <hand/core/kept.hpp>

#include <hand/core/ipc.hpp>
#include <hand/core/keep.hpp>
#include <hand/core/keep_wire.hpp>
#include <hand/core/ring.hpp>

#include <mayag/core/sync.hpp>

#include <toe/thp/thp.hpp>

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <utility>

namespace hand::kept {

namespace {

namespace thp = toe::thp;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kPack = "x-toe-pack-1";
constexpr int kPatience = 5000;   ///< ms for the keeper to answer a step of the dance

/// One tab's link to the keeper, while a Pty holds it.
struct Slot {
    ipc::Conn conn;
    thp::Decoder<thp::Down> in;
    thp::TabId tab{};
    Ring ring;
    std::string prelude;
    std::uint64_t origin = 0;
    bool ending = false;
    int code = -1;
    bool names = false;      ///< the keeper takes this tab's title (ext::kTitleCap)
    bool named = false;      ///< ...and was told one
    std::string title;       ///< the last one it was told
};

}  // namespace
}  // namespace hand::kept

// It owns its connection, its ring mapping and its buffers; the one unique_ptr
// to it moves into the table on open and out of it on release.
MAYAG_SENDABLE(hand::kept::Slot);

namespace hand::kept {
namespace {

// The links by slot number. Taken on open (a spawn task), by the reader's
// tee, and on resize / checkpoint / release (the world lane): never held
// across a wait except the short sends below.
struct Links {
    std::map<int, std::unique_ptr<Slot>> by;
    int next = 0;
    [[nodiscard]] Slot* of(int s) const {
        const auto it = by.find(s);
        return it != by.end() ? it->second.get() : nullptr;
    }
};
mayag::Cell<Links> g_links;

template <class M>
bool send(ipc::Conn& c, const M& m) { return c.send_all(thp::encode(m)); }

/// From the world lane (resize, checkpoint, claim): queue it and push what
/// the socket takes NOW. Never a wait -- a keeper that is busy (or mid
/// upgrade, or gone) must not freeze the window; what is queued goes with
/// drain() (a checkpoint's task), flush() (asked again until it is out), or release().
/// False: the keeper is gone.
template <class M>
bool post(ipc::Conn& c, const M& m) {
    return c.flush() && c.send(thp::encode(m));
}

/// A checkpoint is a whole screen: while one is still queued, a newer one
/// would only add to the pile -- skip it, the next will be newer still.
constexpr std::size_t kCheckpointBacklog = 1u << 20;

/// Read until `done` says a message was the one, or the keeper is gone /
/// silent for kPatience. Messages before it go to `done` too. `records`:
/// whether the keeper writes TabInfo with its length (an older one does
/// not: keep_wire.hpp) -- read as each message arrives, so a hello can set it.
template <class Done>
bool until(ipc::Conn& c, thp::Decoder<thp::Down>& in, Done&& done, const bool* records = nullptr, int patience = kPatience) {
    const auto by = Clock::now() + std::chrono::milliseconds(patience);
    std::string buf;
    for (;;) {
        while (auto m = keep::ext::next(in, records == nullptr || *records))
            if (done(*m)) return true;
        if (in.bad()) return false;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(by - Clock::now()).count();
        if (left <= 0) return false;
        buf.clear();
        const int r = c.read_wait(buf, static_cast<int>(left));
        if (r < 0) return false;
        in.feed(buf);
    }
}

struct Link {
    ipc::Conn conn;
    thp::Decoder<thp::Down> in;
    bool names = false;   ///< the keeper's hello lists ext::kTitleCap
};

std::optional<Link> greet(const Want& w, std::string* why) {
    const auto fail = [&](const char* what) -> std::optional<Link> {
        if (why != nullptr) *why = what;
        return std::nullopt;
    };
    if (!keep::ensure(w.address)) return fail("the keeper did not start");
    Link l{ipc::Conn::connect(w.address.empty() ? ipc::keep_address() : w.address), {}};
    if (!l.conn.ok()) return fail("the keeper is not answering");
    if (!send(l.conn, thp::Hello{.who = "hand", .caps = {"handoff", "checkpoint", "snap=" + std::string{kPack} + ",vt", std::string{keep::ext::kHeldCap}}}))
        return fail("the keeper hung up");
    bool greeted = false;
    if (!until(l.conn, l.in, [&](const thp::Down& m) {
            const auto* h = std::get_if<thp::Hello>(&m);
            if (h != nullptr) l.names = h->cap(keep::ext::kTitleCap).has_value();
            return greeted = h != nullptr;
        }))
        return fail("the keeper did not say hello");
    return l;
}

std::optional<Taken> take(Link l, thp::TabId tab, int cols, int rows, std::uint64_t have, std::string* why, bool ask = false) {
    const auto fail = [&](std::string what) -> std::optional<Taken> {
        if (why != nullptr) *why = std::move(what);
        return std::nullopt;
    };
    thp::Attach a{.tab = tab, .cols = static_cast<std::uint16_t>(cols), .rows = static_cast<std::uint16_t>(rows),
                  .have = have, .formats = {std::string{kPack}}, .flags = thp::Attach::kHandoff};
    if (ask && !send(l.conn, keep::ext::Take{.tab = static_cast<std::uint64_t>(tab)})) return fail("the keeper hung up");
    if (!send(l.conn, a)) return fail("the keeper hung up");
    Taken t;
    t.tab = static_cast<std::uint64_t>(tab);
    std::optional<thp::Handoff> h;
    std::string error;
    const bool got = until(l.conn, l.in, [&](const thp::Down& m) {
        if (const auto* s = std::get_if<thp::Snapshot>(&m); s && s->tab == tab) {
            t.pack = s->data.data;
            t.pack_at = s->at;
        } else if (const auto* e = std::get_if<thp::Error>(&m); e && e->tab == tab) {
            error = e->text;
            return true;
        } else if (const auto* o = std::get_if<thp::Handoff>(&m); o && o->tab == tab) {
            h = *o;
            return true;
        }
        return false;
    });
    if (!got || !h) return fail(error.empty() ? "the keeper did not hand the tab over" : error);
    std::vector<std::intptr_t> hs = l.conn.take(h->handles);
    const auto drop = [&] {
        for (std::intptr_t x : hs) ipc::close_handle(x);
    };
    if (hs.size() < 2 || std::ranges::find(hs, -1) != hs.end() || h->kind != pty_kind()) {
        drop();
        return fail("the keeper's pty could not be taken");
    }
    // the ring is the last handle; the pty's own come before it
    Ring ring = Ring::adopt(hs.back());
    hs.pop_back();
    if (!ring.ok()) {
        drop();
        return fail("the keeper's ring could not be mapped");
    }
    auto s = std::make_unique<Slot>();
    s->tab = tab;
    s->origin = h->from;
    if (h->from < h->at && !ring.copy(h->from, h->at, s->prelude)) {
        // overwritten while we came (nothing writes during a handoff, so
        // only a keeper bug gets here): start from what is still there
        s->origin = ring.first();
        s->prelude.clear();
        (void)ring.copy(s->origin, h->at, s->prelude);
    }
    s->ring = std::move(ring);
    s->conn = std::move(l.conn);
    s->in = std::move(l.in);
    s->names = l.names;
    t.pty.handles = std::move(hs);
    t.pty.pid = static_cast<pid_t>(h->pid);
    t.pty.kept = g_links.with([](Links& l, std::unique_ptr<Slot> made) {
        l.by.emplace(l.next, std::move(made));
        return l.next++;
    }, std::move(s));
    return t;
}

}  // namespace

std::optional<Taken> open(const PtySpec& spec, const Want& w, std::string* why) {
    auto l = greet(w, why);
    if (!l) return std::nullopt;
    thp::Open o{.req = 1, .cols = static_cast<std::uint16_t>(spec.cols), .rows = static_cast<std::uint16_t>(spec.rows),
                .cwd = spec.cwd, .env = spec.env, .flags = w.ephemeral ? thp::Open::kEphemeral : std::uint8_t{0}, .place = w.place};
    if (!spec.shell.empty()) {
        o.argv.push_back(spec.shell);
        o.argv.insert(o.argv.end(), spec.args.begin(), spec.args.end());
    }
    if (!send(l->conn, o)) return std::nullopt;
    std::optional<thp::Opened> opened;
    // at a place, the far keeper starts it: a round trip over ssh, and maybe
    // the far keeper itself first
    if (!until(l->conn, l->in, [&](const thp::Down& m) {
            if (const auto* x = std::get_if<thp::Opened>(&m); x && x->req == o.req) opened = *x;
            return opened.has_value();
        }, nullptr, w.place.empty() ? kPatience : 20000) || !opened) {
        if (why != nullptr) *why = "the keeper did not open the tab";
        return std::nullopt;
    }
    if (opened->tab == thp::TabId::none) {
        if (why != nullptr) *why = opened->error;
        return std::nullopt;
    }
    return take(std::move(*l), opened->tab, spec.cols, spec.rows, 0, why);
}

std::optional<Taken> attach(std::uint64_t tab, int cols, int rows, std::uint64_t have, const Want& w, std::string* why) {
    auto l = greet(w, why);
    if (!l) return std::nullopt;
    return take(std::move(*l), thp::TabId{tab}, cols, rows, have == kNothing ? thp::kNothing : have, why, w.ask);
}

std::vector<Row> list(const std::string& address, std::map<std::string, std::string>* layouts) {
    std::vector<Row> out;
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    if (!c.ok() || !send(c, thp::Hello{.who = "hand"})) return out;
    thp::Decoder<thp::Down> in;
    bool records = true;
    (void)until(c, in, [&](const thp::Down& m) {
        if (const auto* h = std::get_if<thp::Hello>(&m)) records = keep::ext::writes_records(*h);
        if (const auto* l = std::get_if<thp::Layout>(&m); l && layouts != nullptr) (*layouts)[l->who] = l->data.data;   // (sent before the listing)
        const auto* t = std::get_if<thp::Tabs>(&m);
        if (t == nullptr) return false;
        for (const thp::TabInfo& i : t->list)
            if (i.state != thp::TabInfo::State::ended)
                out.push_back(Row{.id = i.id, .title = i.title, .cwd = i.cwd, .program = i.program, .cols = i.cols,
                                  .rows = i.rows, .shown = i.state == thp::TabInfo::State::shown,
                                  .restored = i.state == thp::TabInfo::State::restored, .at = i.at, .place = i.place});
        return true;
    }, &records);
    (void)send(c, thp::Bye{});
    return out;
}

bool save_layout(const std::string& address, const std::string& who, const std::string& data) {
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    if (!c.ok()) return false;
    std::string out = thp::encode(thp::Hello{.who = "hand layout"});
    out += thp::encode(thp::Layout{.who = who, .data = {data}});
    if (!c.send_all(out, 1000)) return false;
    // its hello back: it has read ours, and the layout with it (an older
    // keeper dropped what came after a reply it could not send)
    thp::Decoder<thp::Down> in;
    (void)until(c, in, [](const thp::Down& m) { return std::holds_alternative<thp::Hello>(m); }, nullptr, 1000);
    (void)send(c, thp::Bye{});
    return true;
}

bool reach(const std::string& place, const std::vector<std::string>& argv, const Want& w, std::string* why, int timeout_ms) {
    namespace ext = keep::ext;
    const auto fail = [&](std::string what) {
        if (why != nullptr) *why = std::move(what);
        return false;
    };
    if (!keep::ensure(w.address)) return fail("the keeper did not start");
    ipc::Conn c = ipc::Conn::connect(w.address.empty() ? ipc::keep_address() : w.address);
    // the places' news (x-hand-place), and ssh's questions -- not to answer
    // them (a window does), only to wait as long as one is open
    if (!c.ok() || !send(c, thp::Hello{.who = "hand reach", .caps = {std::string{ext::kCap}, std::string{ext::kPromptCap}}}) ||
        !send(c, ext::Reach{.name = place, .argv = argv}))
        return fail("the keeper is not answering");
    thp::Decoder<ext::Down> in;
    bool records = true, up = false, said = false, places = false, trying = false;
    std::string err;
    auto by = Clock::now() + std::chrono::milliseconds(timeout_ms);
    // a question the user is answering holds the clock, but not for ever
    const auto at_most = Clock::now() + std::chrono::minutes(5);
    std::vector<std::uint32_t> open;   // its questions not yet answered
    std::string buf;
    while (!said) {
        while (auto m = ext::next(in, records)) {
            if (const auto* h = std::get_if<thp::Hello>(&*m)) {
                records = ext::writes_records(*h);
                places = h->cap(ext::kCap).has_value();
                if (!places)
                    return fail("this machine's keeper is from an older hand; a new one takes over once its tabs are closed");
            } else if (const auto* e = std::get_if<thp::Error>(&*m); e && e->code == thp::code::place) {
                err = e->text;
                said = true;
            } else if (const auto* p = std::get_if<ext::Places>(&*m)) {
                for (const ext::PlaceInfo& i : p->list) {
                    if (i.name != place) continue;
                    using S = ext::PlaceInfo::State;
                    // the news from before our reach may be an old drop: only
                    // once it is trying again does "retrying" mean this try failed
                    if (i.state == S::connecting) trying = true;
                    if (i.state == S::up) up = said = true;
                    else if (i.state == S::failed || (i.state == S::retrying && trying)) { err = i.detail; said = true; }
                }
            } else if (const auto* q = std::get_if<ext::Prompt>(&*m); q && q->place == place) {
                if (q->done == 0) {
                    if (std::ranges::find(open, q->id) == open.end()) open.push_back(q->id);
                } else if (std::erase(open, q->id) != 0 && open.empty()) {
                    by = std::min(Clock::now() + std::chrono::milliseconds(timeout_ms), at_most);   // answered: ssh goes on
                }
            }
            if (said) break;
        }
        if (said || in.bad()) break;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>((open.empty() ? by : at_most) - Clock::now()).count();
        if (left <= 0) {
            err = open.empty() ? "no answer from " + place + " in time" : place + "'s question was not answered";
            break;
        }
        buf.clear();
        if (c.read_wait(buf, static_cast<int>(left)) < 0) {
            err = "the keeper went away";
            break;
        }
        in.feed(buf);
    }
    (void)send(c, thp::Bye{});
    return up || fail(err.empty() ? place + " could not be reached" : err);
}

std::string beside(const std::string& address) {
    std::string a = address.empty() ? ipc::keep_address() : address;
    if (a.empty()) return a;
    if (a.ends_with(".sock")) a.insert(a.size() - 5, "-next");
    else a += "-next";   // a Windows pipe name
    return a;
}

std::optional<std::string> places_address(const std::string& address, std::string* why) {
    const auto fail = [&](std::string s) -> std::optional<std::string> {
        if (why != nullptr) *why = std::move(s);
        return std::nullopt;
    };
    if (!keep::ensure(address)) return fail("the keeper did not start");
    const auto here = keep::status(address);
    if (!here) return fail("the keeper is not answering");
    if (here->does_places) return address;
    // too old for places, and it cannot be upgraded in place: a newer keeper
    // beside it keeps the tabs on other machines, until it is gone
    const std::string next = beside(address);
    if (next.empty() || !keep::ensure(next)) return fail("this machine's keeper is from an older hand, and a newer one did not start");
    const auto there = keep::status(next);
    if (!there || !there->does_places) return fail("this machine's keeper is from an older hand, and so is the one beside it");
    return next;
}

std::string prelude(int slot) {
    return g_links.with([](Links& l, int n) {
        Slot* s = l.of(n);
        return s != nullptr ? std::exchange(s->prelude, std::string{}) : std::string{};
    }, slot);
}

void tee(int slot, std::string_view bytes) {
    g_links.with([](Links& l, int n, std::string b) { if (Slot* s = l.of(n)) s->ring.append(b); }, slot, std::string{bytes});
}

std::uint64_t origin(int slot) {
    return g_links.read([](const Links& l, int n) {
        const Slot* s = l.of(n);
        return s != nullptr ? s->origin : std::uint64_t{0};
    }, slot);
}

bool checkpoint(int slot, std::uint64_t at, std::string pack) {
    return g_links.with([](Links& l, int n, std::uint64_t upto, std::string screen) {
        Slot* s = l.of(n);
        if (s == nullptr || !s->conn.flush()) return true;   // (gone: nobody to save it with)
        if (s->conn.queued() > kCheckpointBacklog) return false;
        (void)post(s->conn, thp::Checkpoint{.tab = s->tab, .at = upto, .format = std::string{kPack}, .data = {std::move(screen)}});
        return true;
    }, slot, at, std::move(pack));
}

void name(int slot, std::string title) {
    g_links.with([](Links& l, int n, std::string t) {
        Slot* s = l.of(n);
        if (s == nullptr || !s->names || (s->named && s->title == t)) return;
        if (!post(s->conn, keep::ext::Named{.tab = static_cast<std::uint64_t>(s->tab), .title = t})) return;
        s->named = true;
        s->title = std::move(t);
    }, slot, std::move(title));
}

bool resize(int slot, int cols, int rows, int px_w, int px_h) {
    return g_links.with([](Links& l, int n, int c, int r, int w, int h) {
        Slot* s = l.of(n);
        return s != nullptr &&
               post(s->conn, thp::Size{.tab = s->tab, .cols = static_cast<std::uint16_t>(c), .rows = static_cast<std::uint16_t>(r),
                                       .px_w = static_cast<std::uint16_t>(w), .px_h = static_cast<std::uint16_t>(h)});
    }, slot, cols, rows, px_w, px_h);
}

bool flush(int slot) {
    return g_links.with([](Links& l, int n) {
        Slot* s = l.of(n);
        return s == nullptr || s->conn.queued() == 0 || !s->conn.flush() || s->conn.queued() == 0;   // (gone: nothing will ever go)
    }, slot);
}

void drain(int slot, std::chrono::milliseconds patience) {
    using namespace std::chrono_literals;
    auto nap = 1ms;
    std::size_t before = 0;
    // it takes megabytes as fast as it reads them; one that takes nothing
    // (busy, mid upgrade) is asked less often, and given up on after `patience`
    for (auto idle = 0ms; idle < patience; mayag::pause_for(nap)) {
        const std::size_t left = g_links.with([](Links& l, int n) {
            Slot* s = l.of(n);
            return s != nullptr && s->conn.flush() ? s->conn.queued() : std::size_t{0};
        }, slot);
        if (left == 0) return;
        const bool moved = left != before;
        before = left;
        nap = moved ? 1ms : std::min(nap * 2, 64ms);
        idle = moved ? 0ms : idle + nap;
    }
}

void end(int slot) {
    g_links.with([](Links& l, int n) { if (Slot* s = l.of(n)) s->ending = true; }, slot);
}

void claim(int slot) {
    g_links.with([](Links& l, int n) { if (Slot* s = l.of(n)) (void)post(s->conn, thp::Claim{.tab = s->tab}); }, slot);
}

int code(int slot) {
    return g_links.with([](Links& l, int n) {
        Slot* s = l.of(n);
        if (s == nullptr) return 0;
        if (s->code >= 0) return s->code;
        // it looks at its children once a second: a ping has it look now (keep.cpp)
        if (s->conn.queued() == 0) (void)post(s->conn, thp::Ping{});
        std::string buf;
        const int got = s->conn.read(buf);
        if (got > 0) s->in.feed(buf);
        while (auto m = s->in.next())
            if (const auto* e = std::get_if<thp::Ended>(&*m); e && e->tab == s->tab) s->code = std::max(e->code, 0);
        if (got < 0 && s->code < 0) s->code = 0;   // the keeper is gone: nobody will ever say
        return s->code;
    }, slot);
}

void release(int slot) {
    const auto s = g_links.with([](Links& l, int n) {
        std::unique_ptr<Slot> out;
        if (const auto it = l.by.find(n); it != l.by.end()) {
            out = std::move(it->second);
            l.by.erase(it);
        }
        return out;
    }, slot);
    if (!s) return;
    if (s->ending) (void)send(s->conn, thp::End{.tab = s->tab});
    else (void)send(s->conn, thp::Detach{.tab = s->tab});
    (void)send(s->conn, thp::Bye{});
}

}  // namespace hand::kept

namespace hand {

// ── Pty's keeper side (the platform halves are pty.cpp / pty_win.cpp) ─────────

std::string Pty::prelude() const { return kept >= 0 ? kept::prelude(kept) : std::string{}; }
void Pty::tee(std::string_view bytes) const {
    if (kept >= 0) kept::tee(kept, bytes);
}
std::uint64_t Pty::origin() const { return kept >= 0 ? kept::origin(kept) : 0; }
bool Pty::checkpoint(std::uint64_t at, std::string pack) const {
    return kept < 0 || kept::checkpoint(kept, at, std::move(pack));
}
void Pty::name(std::string title) const {
    if (kept >= 0) kept::name(kept, std::move(title));
}
void Pty::drain(std::chrono::milliseconds patience) const {
    if (kept >= 0) kept::drain(kept, patience);
}
void Pty::end() const {
    if (kept >= 0) kept::end(kept);
}
void Pty::claim() const {
    if (kept >= 0) kept::claim(kept);
}

}  // namespace hand

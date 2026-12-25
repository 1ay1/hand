// hand::kept — how the places this machine's keepers reach are doing, for a
// window (include/hand/core/kept.hpp: watch_places, retry_place).
//
// A window shows tabs kept on other machines. When the link to one drops,
// the tab must say so -- and that the work goes on there -- instead of just
// going quiet. The keeper already tells every link that lists x-hand-place
// (keep_wire.hpp `places`, on every change); this follows that news on its
// own link, beside the tabs' (which are handed-off ptys, deaf to it).

#include <hand/core/kept.hpp>

#include <hand/core/ipc.hpp>
#include <hand/core/keep_wire.hpp>

#include <toe/thp/thp.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace hand::kept {

namespace {

namespace thp = toe::thp;
namespace ext = keep::ext;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

/// The keeper's word for a place, with its schedule ("... · again in 4 s")
/// taken out of the words.
PlaceNow now_of(const ext::PlaceInfo& i, const std::string& address) {
    PlaceNow p{.name = i.name, .state = static_cast<PlaceNow::State>(i.state), .detail = i.detail, .tabs = i.tabs, .who = i.who,
               .address = address, .elsewhere = i.elsewhere, .rtt_ms = i.rtt_ms, .lost = i.lost};
    for (const ext::OpenTab& t : i.open) p.open.push_back({.tab = t.tab, .title = t.title, .cwd = t.cwd, .program = t.program, .by = t.by});
    p.same = i.same;
    p.refused_tab = i.refused_tab;
    p.refused = i.refused.substr(0, 200);
    p.refusals = i.refusals;
    constexpr std::string_view kAgain = " \u00B7 again in ";
    if (const auto at = p.detail.rfind(kAgain); at != std::string::npos) {
        p.retry_in_ms = std::atoi(p.detail.c_str() + at + kAgain.size()) * 1000;
        p.detail.erase(at);
    }
    return p;
}

/// One keeper's link, as the watch keeps it.
struct Watch {
    std::string address;   ///< where it is
    std::string as;        ///< ...as a tab says it (kept_address: "" for this user's)
    ipc::Conn conn;
    thp::Decoder<ext::Down> in;
    bool records = true;
    Clock::time_point next_try{};
    std::vector<PlaceNow> list;
    std::vector<Row> rows;               ///< its tabs, as last told
    bool rows_said = false;
    std::vector<std::uint32_t> asking;   ///< its questions still open, as told

    /// Gone (or never there): its places go with it. True if that changed them.
    bool lost(Clock::duration again) {
        conn = {};
        next_try = Clock::now() + again;
        return !std::exchange(list, {}).empty();
    }
};

}  // namespace

void watch_places(const std::string& address, const std::function<bool()>& stop,
                  const std::function<void(std::vector<PlaceNow>)>& on, const std::function<void(Question)>& asked,
                  const std::function<void(const std::string&, std::vector<Row>)>& listed) {
    std::array<Watch, 2> ws{};
    ws[0].address = address.empty() ? ipc::keep_address() : address;
    ws[0].as = address;
    ws[1].address = beside(address);
    ws[1].as = ws[1].address;
    std::vector<PlaceNow> last;
    bool said = false;
    std::string buf;
    // a keeper gone (or its link): its questions can no longer be answered
    const auto forget = [&](Watch& w) {
        if (listed && (!std::exchange(w.rows, {}).empty() || !w.rows_said)) listed(w.as, {});
        w.rows_said = true;
        if (asked)
            for (const std::uint32_t id : std::exchange(w.asking, {})) asked(Question{.address = w.address, .id = id, .done = true});
    };
    std::vector<std::string> caps{std::string{ext::kCap}};
    if (asked) caps.emplace_back(ext::kPromptCap);
    while (!stop()) {
        bool changed = false;
        for (Watch& w : ws) {
            if (w.address.empty()) continue;
            if (!w.conn.ok()) {
                if (Clock::now() < w.next_try) continue;
                w.conn = ipc::Conn::connect(w.address);
                w.in = {};
                w.records = true;
                if (!w.conn.ok() || !w.conn.send_all(thp::encode(thp::Hello{.who = "hand watch", .caps = caps}), 1000)) {
                    changed = w.lost(1s) || changed;
                    continue;
                }
            }
            buf.clear();
            if (w.conn.read_wait(buf, 50) < 0) {
                changed = w.lost(1s) || changed;
                forget(w);
                continue;
            }
            w.in.feed(buf);
            while (auto m = ext::next(w.in, w.records)) {
                if (const auto* h = std::get_if<thp::Hello>(&*m)) {
                    w.records = ext::writes_records(*h);
                    // a keeper from before places has none to tell: ask again
                    // now and then (it is replaced once its tabs are closed).
                    // Its tabs it tells all the same -- and a keeper that never
                    // has places (Windows: no relay) is the only word the tabs
                    // page gets of what runs in the background there
                    if (!h->cap(ext::kCap) && !listed) {
                        changed = w.lost(10s) || changed;
                        break;
                    }
                } else if (const auto* ts = std::get_if<thp::Tabs>(&*m); ts && listed) {
                    std::vector<Row> rows;
                    for (const thp::TabInfo& i : ts->list)
                        if (i.state != thp::TabInfo::State::ended)
                            rows.push_back(Row{.id = i.id, .title = i.title, .cwd = i.cwd, .program = i.program, .cols = i.cols, .rows = i.rows,
                                               .shown = i.state == thp::TabInfo::State::shown, .at = 0, .place = i.place});
                    if (!w.rows_said || !std::ranges::equal(rows, w.rows, [](const Row& a, const Row& b) {
                            return a.id == b.id && a.title == b.title && a.cwd == b.cwd && a.program == b.program && a.shown == b.shown && a.place == b.place;
                        })) {
                        w.rows = rows;
                        w.rows_said = true;
                        listed(w.as, std::move(rows));
                    }
                } else if (const auto* p = std::get_if<ext::Places>(&*m)) {
                    std::vector<PlaceNow> l;
                    for (const ext::PlaceInfo& i : p->list) l.push_back(now_of(i, w.as));
                    if (l != w.list) {
                        w.list = std::move(l);
                        changed = true;
                    }
                } else if (const auto* q = std::get_if<ext::Prompt>(&*m); q && asked) {
                    const bool done = q->done != 0;
                    const auto at = std::ranges::find(w.asking, q->id);
                    if (done == (at == w.asking.end())) continue;   // nothing new: a repeat, or one never told
                    if (done) w.asking.erase(at);
                    else w.asking.push_back(q->id);
                    asked(Question{.address = w.address, .id = q->id, .place = q->place, .text = q->text,
                                   .kind = static_cast<Question::Kind>(q->kind), .done = done});
                }
            }
            if (w.conn.ok() && w.in.bad()) {
                changed = w.lost(1s) || changed;
                forget(w);
            }
        }
        if (changed || !said) {
            std::vector<PlaceNow> all = ws[0].list;
            all.insert(all.end(), ws[1].list.begin(), ws[1].list.end());
            if (!said || all != last) {
                last = all;
                said = true;
                on(std::move(all));
            }
        }
    }
    for (Watch& w : ws)
        if (w.conn.ok()) (void)w.conn.send_all(thp::encode(thp::Bye{}), 200);
}

bool answer(const std::string& address, std::uint32_t id, const std::string& text, bool cancel) {
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    if (!c.ok()) return false;
    std::string out = thp::encode(thp::Hello{.who = "hand answer", .caps = {std::string{ext::kCap}}});
    out += thp::encode(ext::Answer{.id = id, .cancel = cancel ? std::uint8_t{1} : std::uint8_t{0}, .text = text});
    if (!c.send_all(out, 1000)) return false;
    // its hello back: it has read the answer too (see save_layout)
    thp::Decoder<ext::Down> in;
    std::string buf;
    const auto by = Clock::now() + 1s;
    bool heard = false;
    while (!heard && Clock::now() < by && !in.bad()) {
        buf.clear();
        if (c.read_wait(buf, 100) < 0) break;
        in.feed(buf);
        while (auto m = in.next()) heard = heard || std::holds_alternative<thp::Hello>(*m);
    }
    (void)c.send_all(thp::encode(thp::Bye{}), 200);
    return true;
}

bool retry_place(const std::string& address, const std::string& place) {
    for (const std::string& a : {address.empty() ? ipc::keep_address() : address, beside(address)}) {
        ipc::Conn c = ipc::Conn::connect(a);
        if (!c.ok() || !c.send_all(thp::encode(thp::Hello{.who = "hand retry", .caps = {std::string{ext::kCap}}}))) continue;
        thp::Decoder<ext::Down> in;
        bool records = true, knows = false, heard = false;
        const auto by = Clock::now() + 2s;
        std::string buf;
        while (!heard && Clock::now() < by) {
            while (auto m = ext::next(in, records)) {
                if (const auto* h = std::get_if<thp::Hello>(&*m)) {
                    records = ext::writes_records(*h);
                    if (!h->cap(ext::kCap)) heard = true;   // too old: it knows no place
                } else if (const auto* p = std::get_if<ext::Places>(&*m)) {
                    for (const ext::PlaceInfo& i : p->list) knows = knows || i.name == place;
                    heard = true;
                }
                if (heard) break;
            }
            if (heard || in.bad()) break;
            buf.clear();
            if (c.read_wait(buf, 100) < 0) break;
            in.feed(buf);
        }
        if (!knows) continue;
        // a reach without a recipe: the one it has, now (keep_wire.hpp)
        const bool sent = c.send_all(thp::encode(ext::Reach{.name = place}));
        (void)c.send_all(thp::encode(thp::Bye{}), 200);
        return sent;
    }
    return false;
}

namespace {
/// One word to the keeper at `address` and its hello back: it has read the word
/// too (see save_layout).
bool tell(const std::string& address, std::string_view who, const std::string& word) {
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    if (!c.ok()) return false;
    std::string out = thp::encode(thp::Hello{.who = std::string{who}, .caps = {std::string{ext::kCap}}});
    out += word;
    if (!c.send_all(out, 1000)) return false;
    thp::Decoder<ext::Down> in;
    std::string buf;
    const auto by = Clock::now() + 1s;
    bool heard = false;
    while (!heard && Clock::now() < by && !in.bad()) {
        buf.clear();
        if (c.read_wait(buf, 100) < 0) break;
        in.feed(buf);
        while (auto m = in.next()) heard = heard || std::holds_alternative<thp::Hello>(*m);
    }
    (void)c.send_all(thp::encode(thp::Bye{}), 200);
    return true;
}
}  // namespace

bool take_back(const std::string& address, std::uint64_t tab) { return tell(address, "hand take", thp::encode(ext::Take{.tab = tab})); }
bool end_tab(const std::string& address, std::uint64_t tab) { return tab != 0 && tell(address, "hand end", thp::encode(thp::End{.tab = thp::TabId{tab}})); }
void leave_place(const std::string& address, const std::string& place) {
    for (const std::string& a : {address.empty() ? ipc::keep_address() : address, beside(address)})
        (void)tell(a, "hand leave", thp::encode(ext::Leave{.name = place}));   // (one that does not know it: nothing to do)
}

void watch_wanted(const std::string& address, const std::function<bool(std::intptr_t, int)>& wait,
                  const std::function<void(std::uint64_t, std::string)>& wanted, const std::function<void(std::uint64_t)>& gone,
                  const std::function<void(std::vector<PlaceNow::Open>)>& lent) {
    const std::string at = address.empty() ? ipc::keep_address() : address;
    std::vector<std::uint64_t> asked;   // what was wanted, until it ends (kept across a keeper's restart)
    std::string buf;
    int again = 0;
    while (wait(-1, again)) {
        again = 1000;   // a keeper that is not there, or went: found again
        ipc::Conn c = ipc::Conn::connect(at);
        if (!c.ok() || !c.send_all(thp::encode(thp::Hello{.who = "hand wanted", .caps = {std::string{ext::kYieldCap}}}), 1000)) continue;
        thp::Decoder<ext::Down> in;
        bool records = true, on = true;
        while (on) {
            buf.clear();
            if (c.read(buf) < 0) break;
            in.feed(buf);
            while (auto m = ext::next(in, records)) {
                if (const auto* h = std::get_if<thp::Hello>(&*m)) {
                    records = ext::writes_records(*h);
                    if (!h->cap(ext::kYieldCap)) {   // an older keeper never asks: it is replaced in place, or once its tabs close
                        again = 10000;
                        on = false;
                        break;
                    }
                } else if (const auto* y = std::get_if<ext::Yield>(&*m)) {
                    if (std::ranges::find(asked, y->tab) == asked.end()) asked.push_back(y->tab);
                    wanted(y->tab, y->by.substr(0, 64));
                } else if (const auto* out = std::get_if<ext::Lent>(&*m)) {
                    std::vector<PlaceNow::Open> list;
                    for (const ext::OpenTab& t : out->list) list.push_back({.tab = t.tab, .title = t.title, .cwd = t.cwd, .program = t.program, .by = t.by.substr(0, 64)});
                    lent(std::move(list));
                } else if (const auto* ts = std::get_if<thp::Tabs>(&*m)) {
                    std::erase_if(asked, [&](std::uint64_t id) {
                        const bool runs = std::ranges::any_of(ts->list, [&](const thp::TabInfo& i) { return i.id == id && i.state != thp::TabInfo::State::ended; });
                        if (!runs) gone(id);
                        return !runs;
                    });
                }
            }
            if (!on || in.bad()) break;
            if (!wait(c.readable(), -1)) {
                (void)c.send_all(thp::encode(thp::Bye{}), 200);
                return;
            }
        }
    }
}

void watch_peek(const std::string& address, std::uint64_t tab, const std::function<bool(std::intptr_t, int)>& wait,
                const std::function<void(Look)>& on, int every_ms) {
    using S = ext::Peeked::State;
    const std::string at = address.empty() ? ipc::keep_address() : address;
    std::uint64_t have = thp::kNothing;
    std::string said;   // why there is nothing to show, as last told (told once)
    bool told = false;
    const auto none = [&](const std::string& why) {
        if (told && have == thp::kNothing && why == said) return;
        have = thp::kNothing;
        said = why;
        told = true;
        on(Look{.why = why});
    };
    std::string buf;
    std::uint32_t req = 0;
    int again = 0;
    // Each look waits at its keeper until the screen changes (Peek.wait), so this asks once
    // per change: at most every kQuick ms while it prints (~30 a second), and nothing at
    // all while it is still. A keeper that answers `same` at once (it holds no more looks)
    // is asked less and less often, up to every `every_ms`.
    constexpr int kQuick = 30;
    int pace = 0;
    while (wait(-1, again)) {
        again = 1000;   // a keeper that is not there, or went: found again
        ipc::Conn c = ipc::Conn::connect(at);
        if (!c.ok() || !c.send_all(thp::encode(thp::Hello{.who = "hand peek", .caps = {std::string{ext::kPeekCap}}}), 1000)) continue;
        thp::Decoder<ext::Down> in;
        bool records = true, open = true, can = false, asked = false;
        auto asked_at = Clock::now() - std::chrono::milliseconds(pace);
        const auto greet_by = Clock::now() + 5s;
        while (open) {
            buf.clear();
            if (c.read(buf) < 0) break;
            in.feed(buf);
            while (auto m = ext::next(in, records)) {
                if (const auto* h = std::get_if<thp::Hello>(&*m)) {
                    records = ext::writes_records(*h);
                    can = h->cap(ext::kPeekCap).has_value();
                    if (!can) {   // an older keeper: it is replaced in place, or once its tabs close
                        none("this keeper is older: no preview until it is replaced");
                        again = 10000;
                        open = false;
                        break;
                    }
                } else if (const auto* k = std::get_if<ext::Peeked>(&*m); k != nullptr && asked && k->req == req) {
                    asked = false;
                    if (k->state == S::screen && !k->data.data.empty() && k->cols > 0 && k->rows > 0) {
                        have = k->at;
                        told = true;
                        said.clear();
                        pace = kQuick;
                        on(Look{.at = k->at, .cols = k->cols, .rows = k->rows, .pack = k->data.data});
                    } else if (k->state != S::same) {
                        pace = every_ms;
                        none(k->why.empty() ? std::string{"nothing to show"} : k->why.substr(0, 128));
                    } else {   // held and still the same: asked again at once; not held: eased off
                        const bool held = Clock::now() - asked_at > 200ms;
                        pace = held ? 0 : std::min(std::max(pace, kQuick) * 2, every_ms);
                    }
                }
            }
            if (!open || in.bad()) break;
            const auto now = Clock::now();
            if (!can && now >= greet_by) break;                 // it never said hello: not a keeper worth waiting on
            if (asked && now - asked_at > 4s) asked = false;    // never answered (a held look comes back within ~2 s): asked again
            const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - asked_at).count();
            int ms = 1000;
            if (can && !asked) {
                if (since >= pace) {
                    if (!c.send_all(thp::encode(ext::Peek{.req = ++req, .tab = tab, .have = have, .wait = 1}), 500)) break;
                    asked = true;
                    asked_at = now;
                } else {
                    ms = static_cast<int>(pace - since);
                }
            }
            if (!wait(c.readable(), ms)) {
                (void)c.send_all(thp::encode(thp::Bye{}), 200);
                return;
            }
        }
    }
}

void watch_glances(const std::string& address, const std::function<bool(std::intptr_t, int)>& wait,
                   const std::function<void(std::uint64_t, Look)>& on, int every_ms) {
    using S = ext::Peeked::State;
    const std::string at = address.empty() ? ipc::keep_address() : address;
    // each tab's screen as last had: kept across a keeper that went and came back (its tabs keep their ids)
    struct Seen {
        std::uint64_t have = thp::kNothing;
        bool none = false;   ///< told there is nothing to show
        int rest = 0;        ///< ...and not asked again for this many rounds
    };
    std::map<std::uint64_t, Seen> seen;
    constexpr std::size_t kMaxTabs = 256;   // glanced at: a keeper that lists more is still listed, its rows just say less
    std::string buf;
    std::uint32_t req = 0;
    int again = 0;
    while (wait(-1, again)) {
        again = 1000;   // a keeper that is not there, or went: found again
        ipc::Conn c = ipc::Conn::connect(at);
        if (!c.ok() || !c.send_all(thp::encode(thp::Hello{.who = "hand glance", .caps = {std::string{ext::kPeekCap}}}), 1000)) continue;
        thp::Decoder<ext::Down> in;
        bool records = true, open = true, can = false, asked = false;
        std::vector<std::uint64_t> tabs, due;   // as listed; still to ask this round (the last first)
        std::uint64_t asking = 0;
        auto asked_at = Clock::now(), round_at = Clock::now();
        const auto greet_by = Clock::now() + 5s;
        while (open) {
            buf.clear();
            if (c.read(buf) < 0) break;
            in.feed(buf);
            while (auto m = ext::next(in, records)) {
                if (const auto* h = std::get_if<thp::Hello>(&*m)) {
                    records = ext::writes_records(*h);
                    can = h->cap(ext::kPeekCap).has_value();
                    if (!can) {   // an older keeper: it is replaced in place, or once its tabs close
                        again = 10000;
                        open = false;
                        break;
                    }
                } else if (const auto* ts = std::get_if<thp::Tabs>(&*m)) {
                    tabs.clear();
                    for (const thp::TabInfo& i : ts->list)
                        if (i.state != thp::TabInfo::State::ended && tabs.size() < kMaxTabs) tabs.push_back(i.id);
                    std::erase_if(seen, [&](const auto& s) { return std::ranges::find(tabs, s.first) == tabs.end(); });
                    std::erase_if(due, [&](std::uint64_t id) { return std::ranges::find(tabs, id) == tabs.end(); });
                } else if (const auto* k = std::get_if<ext::Peeked>(&*m); k != nullptr && asked && k->req == req) {
                    asked = false;
                    if (std::ranges::find(tabs, asking) == tabs.end()) continue;   // (it went meanwhile)
                    Seen& s = seen[asking];
                    if (k->state == S::screen && !k->data.data.empty() && k->cols > 0 && k->rows > 0) {
                        s = Seen{.have = k->at};
                        on(asking, Look{.at = k->at, .cols = k->cols, .rows = k->rows, .pack = k->data.data});
                    } else if (k->state != S::same) {
                        if (!s.none) on(asking, Look{.why = k->why.empty() ? std::string{"nothing to show"} : k->why.substr(0, 128)});
                        s = Seen{.none = true, .rest = 5};
                    }
                }
            }
            if (!open || in.bad()) break;
            const auto now = Clock::now();
            if (!can && now >= greet_by) break;                 // it never said hello: not a keeper worth waiting on
            if (asked && now - asked_at > 3s) asked = false;    // never answered: the next one (it is asked again next round)
            int ms = 1000;
            if (can && !asked) {
                if (due.empty() && now >= round_at) {
                    for (auto it = tabs.rbegin(); it != tabs.rend(); ++it)
                        if (Seen& s = seen[*it]; s.rest > 0) --s.rest;
                        else due.push_back(*it);
                    round_at = now + std::chrono::milliseconds(every_ms);
                }
                if (!due.empty()) {
                    asking = due.back();
                    due.pop_back();
                    if (!c.send_all(thp::encode(ext::Peek{.req = ++req, .tab = asking, .have = seen[asking].have}), 500)) break;
                    asked = true;
                    asked_at = now;
                } else {
                    ms = std::max(1, static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(round_at - now).count()));
                }
            }
            if (!wait(c.readable(), ms)) {
                (void)c.send_all(thp::encode(thp::Bye{}), 200);
                return;
            }
        }
    }
}

}  // namespace hand::kept

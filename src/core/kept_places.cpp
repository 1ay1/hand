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
                  const std::function<void(std::vector<PlaceNow>)>& on, const std::function<void(Question)>& asked) {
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
                    // now and then (it is replaced once its tabs are closed)
                    if (!h->cap(ext::kCap)) {
                        changed = w.lost(10s) || changed;
                        break;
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

bool take_back(const std::string& address, std::uint64_t tab) {
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    if (!c.ok()) return false;
    std::string out = thp::encode(thp::Hello{.who = "hand take", .caps = {std::string{ext::kCap}}});
    out += thp::encode(ext::Take{.tab = tab});
    if (!c.send_all(out, 1000)) return false;
    // its hello back: it has read the take too (see save_layout)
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

}  // namespace hand::kept

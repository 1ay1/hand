// hand::cli::checks — a terminal's end of a THP link, for the keeper suites
// (keep_places, ssh_live): what it was sent, per tab, and helpers to wait.
#pragma once

#include <hand/core/ipc.hpp>
#include <hand/core/keep_wire.hpp>

#include <toe/term/update.hpp>
#include <toe/thp/thp.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace hand::cli::checks::thpw {

namespace thp = toe::thp;
namespace ext = keep::ext;
using Clock = std::chrono::steady_clock;

/// One terminal's end of a link (it reads hand's extension too).
struct Win {
    ipc::Conn conn;
    thp::Decoder<ext::Down> in;
    std::vector<ext::Down> got;
    std::map<std::uint64_t, std::string> out;   ///< tab -> every `out` byte (and `vt` snapshot), in order
    std::map<std::uint64_t, std::int32_t> ended;
    std::vector<ext::Prompt> prompts;

    template <class M>
    void send(const M& m) { (void)conn.send(thp::encode(m)); }
    void take() {
        (void)conn.flush();
        std::string bytes;
        if (conn.read(bytes) > 0) in.feed(bytes);
        while (auto m = in.next()) {
            if (const auto* o = std::get_if<thp::Out>(&*m)) out[static_cast<std::uint64_t>(o->tab)] += o->data.data;
            if (const auto* s = std::get_if<thp::Snapshot>(&*m); s && s->format == "vt") out[static_cast<std::uint64_t>(s->tab)] += s->data.data;
            if (const auto* e = std::get_if<thp::Ended>(&*m)) ended[static_cast<std::uint64_t>(e->tab)] = e->code;
            if (const auto* p = std::get_if<ext::Prompt>(&*m)) prompts.push_back(*p);
            if (const auto* p = std::get_if<thp::Ping>(&*m)) send(thp::Pong{.id = p->id});   // (§7.1: at once)
            got.push_back(std::move(*m));
        }
    }
    /// take(), waiting up to `ms` for bytes (no keeper to step in this process)
    void take_wait(int ms) {
        (void)conn.flush();
        std::string bytes;
        if (conn.read_wait(bytes, ms) > 0) in.feed(bytes);
        take();
    }
    template <class M>
    [[nodiscard]] const M* last() const {
        for (auto it = got.rbegin(); it != got.rend(); ++it)
            if (const auto* m = std::get_if<M>(&*it)) return m;
        return nullptr;
    }
    [[nodiscard]] std::optional<ext::PlaceInfo> place(std::string_view name) const {
        if (const auto* p = last<ext::Places>())
            for (const auto& i : p->list)
                if (i.name == name) return i;
        return std::nullopt;
    }
    [[nodiscard]] std::vector<thp::TabInfo> tabs_at(std::string_view place) const {
        std::vector<thp::TabInfo> r;
        if (const auto* t = last<thp::Tabs>())
            for (const auto& i : t->list)
                if (i.place == place && i.state != thp::TabInfo::State::ended) r.push_back(i);
        return r;
    }
    [[nodiscard]] std::string seen(thp::TabId t) const {
        const auto it = out.find(static_cast<std::uint64_t>(t));
        return it == out.end() ? std::string{} : it->second;
    }
};

using Step = std::function<void()>;

/// Step the keepers in this process, read `ws`, until `done` or `ms`.
inline bool until(const Step& step, std::initializer_list<Win*> ws, const std::function<bool()>& done, int ms) {
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < end) {
        step();
        for (Win* w : ws) w->take();
        if (done()) return true;
    }
    return false;
}

inline Win hello(const std::string& addr, std::vector<std::string> caps = {std::string{ext::kCap}, "x-hand-prompt"}) {
    Win w;
    w.conn = ipc::Conn::connect(addr);
    w.send(thp::Hello{.who = "hand-test", .caps = std::move(caps)});
    return w;
}

inline thp::TabId opened(const Win& w, std::uint32_t req) {
    for (const auto& m : w.got)
        if (const auto* o = std::get_if<thp::Opened>(&m); o && o->req == req) return o->tab;
    return thp::TabId::none;
}
inline bool has_opened(const Win& w, std::uint32_t req) {
    return std::ranges::any_of(w.got, [&](const ext::Down& m) {
        const auto* o = std::get_if<thp::Opened>(&m);
        return o != nullptr && o->req == req;
    });
}

/// The screen and history of `m`, as plain text.
inline std::string text_of(const toe::term::Model& m) {
    const auto& s = m.screen;
    std::string t;
    const std::int64_t n = s.viewport_to_abs(0) + s.scroll_offset() + s.size().rows;
    for (std::int64_t r = 0; r < n; ++r) {
        std::string line;
        for (const auto& c : s.abs_row_cells(r)) line.push_back(c.cp > 0 && c.cp < 0x80 ? static_cast<char>(c.cp) : ' ');
        while (!line.empty() && line.back() == ' ') line.pop_back();
        t += line;
        t += '\n';
    }
    return t;
}
/// The screen and history `bytes` draw on an 80x24 terminal, as plain text.
inline std::string text_of(std::string_view bytes, int cols = 80, int rows = 24) {
    toe::term::Model m{toe::term::Config{}, toe::Extent{cols, rows}};
    (void)toe::term::feed_output(m, bytes);
    return text_of(m);
}

}  // namespace hand::cli::checks::thpw

// hand::view — the tabs page (ctrl+shift+l): every tab that runs, by
// machine, each with where it is shown now. A page like the hosts: a tab of
// its own, edge to edge.

#include "view.hpp"

#include <algorithm>
#include <cctype>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

Node tabs_page(const Ctx& c, const Model& m) {
    const Theme& t = c.theme;
    const auto paper = rgb(m.palette.bg), ink = rgb(m.palette.fg);
    const auto accent = rgb(m.palette.ansi[4]), green = rgb(m.palette.ansi[2]), amber = rgb(m.palette.ansi[3]), red = rgb(m.palette.ansi[1]);
    const auto muted = ink.fade(0.62f), faint = ink.fade(0.42f), line = mix(paper, ink, 0.12f);
    const auto [fs, row_h, head_h] = tabs_sizes(t);
    // wide enough: the list, and beside it the selected tab's screen, live. Narrow and
    // tall: the screen under the list (tabs.preview off: the list alone)
    const float full = std::max(m.size.x - fs * 3.0f, 120.0f);
    const bool wide = m.cfg.tabs_preview && full >= fs * 98.0f && m.size.y >= fs * 30.0f;
    const bool stacked = m.cfg.tabs_preview && !wide && full >= fs * 40.0f && m.size.y >= fs * 58.0f;
    const float stack_h = stacked ? std::round(std::clamp(m.size.y * 0.36f, fs * 14.0f, fs * 36.0f)) : 0.0f;
    const float gutter = wide ? fs * 1.8f : 0.0f;
    const float cw = wide ? std::clamp(full * 0.45f, fs * 52.0f, fs * 70.0f) : std::min(full, fs * 78.0f);
    const float pw = wide ? std::min(full - cw - gutter, fs * 92.0f) : stacked ? cw : 0.0f;
    const float side = std::max((m.size.x - cw - gutter - (wide ? pw : 0.0f)) * 0.5f, 0.0f);

    const std::vector<TabRow> rows = tab_rows(m);
    const auto& pg = m.ssh.tabs_page;
    const int sel = rows.empty() ? -1 : std::clamp(pg.sel, 0, static_cast<int>(rows.size()) - 1);
    using W = TabRow::Where;

    // ── the head: what this is, how much of it, what narrows it ──────────────
    std::size_t machines = 0, shown_here = 0, tabs = 0, marked = 0, armed = 0;
    for (const TabRow& r : rows) {
        if (r.where == W::unlinked) continue;   // (a machine to link, not a tab)
        machines += r.head ? 1 : 0;
        shown_here += r.where == W::here ? 1 : 0;
        marked += r.marked ? 1 : 0;
        armed += r.armed ? 1 : 0;
        ++tabs;
    }
    std::string count = std::to_string(tabs) + (tabs == 1 ? " tab" : " tabs");
    if (machines > 1) count += " \u00B7 " + std::to_string(machines) + " machines";
    if (shown_here < tabs && shown_here > 0) count += " \u00B7 " + std::to_string(shown_here) + " in this window";
    if (marked > 0) count = std::to_string(marked) + " marked \u00B7 " + count;
    std::vector<Node> col;
    col.push_back((h(text_owned("Tabs") | font(fs * 1.55f) | semibold | fg(ink), spacer(),
                     text_owned(std::move(count)) | font(fs) | fg(muted))
                   | align(Align::end) | width(pct(100)) | pad(fs * 1.6f, 0, fs * 0.35f, 0)).build());
    if (pg.filter.empty())
        col.push_back((text_owned("every tab that runs, here and on the machines this one reaches \u00B7 type a name, a word on a tab's screen, or a host to link")
                       | font(fs) | fg(faint) | ellipsis | min_size(0, 0) | width(pct(100)) | pad(0, 0, fs * 0.5f, 0)).build());
    else
        col.push_back((h(text_owned("narrowed to") | font(fs) | fg(faint),
                         text_owned(pg.filter) | font(fs) | monospace | fg(ink) | pad(fs * 0.1f, fs * 0.45f) | radius(t.rounded(4.0f))
                             | bg(accent.fade(0.16f)) | border(1.0f, accent.fade(0.5f)),
                         text_owned("\u232B erases \u00B7 esc clears") | font(fs * 0.9f) | fg(faint))
                       | gap(fs * 0.5f) | align(Align::center) | width(pct(100)) | pad(0, 0, fs * 0.5f, 0)).build());

    // ── the rows: a list that scrolls ───────────────────────────────────────────
    // a machine's rows, as listed: where they start, how many are tabs, how many of those
    // could come here, how many its head ends (this computer's: those in the background),
    // and whether its hand is too old to hand one over
    struct Of { std::size_t first = 0, tabs = 0, can = 0, ends = 0, armed = 0; bool stuck = false; };
    const auto of = [&](const std::string& machine) {
        Of o;
        bool seen = false;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const TabRow& k = rows[i];
            if (k.machine != machine) continue;
            if (!seen) o.first = i;
            seen = true;
            if (k.where == W::unlinked) continue;
            ++o.tabs;
            o.can += k.where != W::here && !k.verb().empty() ? 1 : 0;
            o.stuck = o.stuck || k.where == W::stuck;
            if (!k.endable() || k.ending || (machine.empty() && k.where != W::background)) continue;
            ++o.ends;
            o.armed += k.armed ? 1 : 0;
        }
        return o;
    };
    // another machine, linked, with tabs: they can have a window of their own
    const auto windowed = [&](const std::string& machine) {
        if (machine.empty() || of(machine).tabs == 0) return false;
        const auto p = m.ssh.places.find(machine);
        return p != m.ssh.places.end() && p->second.now.state == kept::PlaceNow::State::up;
    };
    const auto head_chip = [&](std::uint64_t id, std::string label_, auto tint, bool full = false) {
        const bool hot = c.hovered(id) || full;
        return (h(text_owned(std::move(label_)) | font(fs * 0.88f) | fg(hot ? readable_on(tint) : tint))
                | center | height(fs * 1.55f) | pad(0, fs * 0.7f) | radius(t.rounded(5.0f)) | bg(hot ? tint : tint.fade(0.12f))
                | pointer_cursor | role(a11y::Role::button) | id_of_raw(id)).build();
    };
    const auto machine_head = [&](const TabRow& r) {
        const Of o = of(r.machine);
        const std::size_t n = o.tabs;
        std::string name = r.machine.empty() ? std::string{"THIS COMPUTER"} : r.machine;
        std::ranges::transform(name, name.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
        std::string note = r.machine.empty() ? m.env.host_name : std::string{};
        auto tone = faint;
        if (const auto p = m.ssh.places.find(r.machine); !r.machine.empty() && p != m.ssh.places.end()) {
            using S = kept::PlaceNow::State;
            const kept::PlaceNow& now = p->second.now;
            if (now.state == S::up) {
                note = now.rtt_ms > 0 ? std::to_string(now.rtt_ms) + " ms away" : std::string{"linked"};
                for (const auto& [other, link] : m.ssh.places)   // (its other names here: the same keeper answers them)
                    if (link.now.same == r.machine) note += " \u00B7 also " + other;
            } else {
                note = now.state == S::failed ? "unreachable \u00B7 its tabs run on there" : "reconnecting\u2026 \u00B7 its tabs run on there";
                tone = amber;
            }
        } else if (!r.machine.empty()) {
            note = r.where == W::unlinked ? std::string{} : "over ssh from this window";   // a plain ssh tab: no keeper there holds it
        }
        std::vector<Node> cells;
        cells.push_back((text_owned(std::move(name)) | font(fs * 0.82f) | semibold | tracking(1.0f) | fg(muted)).build());
        cells.push_back((text_owned(std::move(note)) | font(fs * 0.9f) | fg(tone) | ellipsis | min_size(0, 0)).build());
        cells.push_back(spacer().build());
        // its hand is from before tabs could be asked for: this one goes there (its keeper takes it up by itself)
        if (o.stuck && m.ssh.book.find(r.machine) != nullptr)
            cells.push_back(head_chip(part_id("tabsup", o.first), m.ssh.installing.contains(r.machine) ? "updating hand there\u2026" : "update hand there", accent));
        if (o.can > 1) cells.push_back(head_chip(part_id("tabsall", o.first), (r.machine.empty() ? "bring all " : "open all ") + std::to_string(o.can) + " here", accent));
        if (windowed(r.machine)) cells.push_back(head_chip(part_id("tabswin", o.first), n == 1 ? "in a new window" : "all in a new window", accent));
        // all of them ended, asked twice (this computer's: the ones no window shows)
        if (o.ends > 1) {
            const bool asked = o.armed == o.ends;
            const std::string many = std::to_string(o.ends);
            cells.push_back(head_chip(part_id("tabsend", o.first), asked ? "again: end all " + many : r.machine.empty() ? "end " + many + " in the background" : "end all " + many, red, asked));
        }
        if (!r.machine.empty() && m.ssh.places.contains(r.machine)) cells.push_back(head_chip(part_id("tabsun", o.first), "unlink", ink.fade(0.62f)));
        if (n > 0) cells.push_back((text_owned(std::to_string(n) + (n == 1 ? " tab" : " tabs")) | font(fs * 0.9f) | fg(faint)).build());
        return (h(std::move(cells))
                | gap(fs * 0.7f) | align(Align::end) | width(pct(100)) | height(head_h) | pad(0, fs * 0.6f, fs * 0.45f, fs * 0.6f) | bg(paper)).build();
    };
    const auto blank = [](float tall) { return (box() | width(pct(100)) | height(tall)).build(); };

    if (rows.empty()) {
        col.push_back((v(text_owned(pg.filter.empty() ? std::string{"no tab runs"} : "no tab matches \u201C" + pg.filter + "\u201D") | font(fs * 1.1f) | fg(muted))
                       | center | width(pct(100)) | height(row_h * 4.0f)).build());
    }
    const auto tone_of = [&](const TabRow& r) {
        return r.where == W::here ? green : r.where == W::background || r.where == W::offline || r.where == W::unlinked ? muted : r.where == W::lent || r.where == W::third ? amber : accent;
    };
    const auto row_node = [&](std::size_t i) -> Node {
        const TabRow& r = rows[i];
        const std::uint64_t id = part_id("tabsp", i);
        const bool on = static_cast<int>(i) == sel, hot = c.hovered(id);
        const auto tone = tone_of(r);
        const std::string verb = r.verb();
        std::vector<Node> cells;
        // its dot: where it is shown -- and its mark (a click on it marks the row, as tab does)
        {
            const std::uint64_t mid = part_id("tabsm", i);
            const bool can_mark = r.where != W::unlinked;
            const bool mhot = can_mark && c.hovered(mid);
            Node dot = (h(text_owned(r.marked ? "\u25C6" : mhot ? "\u25C7" : r.where == W::background || r.where == W::offline || r.where == W::unlinked ? "\u25CB" : "\u25CF")
                          | font(fs * 0.8f) | fg(r.marked || mhot ? accent : tone))
                        | center | width(fs * 1.3f) | height(row_h)).build();
            cells.push_back(can_mark ? (h(std::move(dot)) | pointer_cursor | role(a11y::Role::button) | label(r.marked ? "unmark" : "mark") | id_of_raw(mid)).build() : std::move(dot));
        }
        cells.push_back((text_owned(r.name) | font(fs) | monospace | fg(ink) | ellipsis | min_size(0, 0) | max_size(fs * (r.tail.empty() ? 20.0f : 13.0f), 1e4f)).build());
        if (r.tail.empty()) {
            cells.push_back((text_owned(r.folder) | font(fs * 0.9f) | monospace | fg(faint) | ellipsis | min_size(0, 0) | grow()).build());
        } else {
            // what it shows now: its last line (brighter while it prints), or the line that has what was typed
            cells.push_back((text_owned(r.folder) | font(fs * 0.9f) | monospace | fg(faint) | ellipsis | min_size(0, 0) | max_size(fs * 11.0f, 1e4f)).build());
            if (r.printing && !r.found) cells.push_back((text_owned("\u25B8") | font(fs * 0.8f) | fg(green)).build());
            cells.push_back((text_owned(r.tail) | font(fs * 0.9f) | monospace | fg(r.found ? accent : r.printing ? ink.fade(0.92f) : ink.fade(0.55f)) | ellipsis | min_size(0, 0) | grow()).build());
        }
        // where it is shown -- or what was just asked of it
        if (r.armed)
            cells.push_back((text_owned(chord(m, "del", "\u2326") + " again ends it" + (r.where == W::here || r.where == W::background ? "" : " \u00B7 where it is shown too"))
                             | font(fs * 0.9f) | semibold | fg(red) | ellipsis | min_size(0, 0)).build());
        else if (r.ending)
            cells.push_back((text_owned("ending\u2026") | font(fs * 0.9f) | fg(faint)).build());
        else
            cells.push_back((text_owned(r.state(m.tab_count())) | font(fs * 0.9f) | fg(r.where == W::stuck ? faint : tone) | ellipsis | min_size(0, 0)).build());
        // (one width for every action: the column of where each is lines up)
        const float chip_w = fs * 7.4f;
        if (!verb.empty() && !r.ending)
            cells.push_back((h(text_owned(r.sid != kNoSession && r.where != W::here ? std::string{"take back"} : verb) | font(fs * 0.9f) | fg(on || hot ? readable_on(accent) : accent),
                               text_owned(on ? "\u23CE" : "") | font(fs * 0.8f) | fg(readable_on(accent).fade(0.8f)))
                             | gap(on ? fs * 0.4f : 0.0f) | center | height(fs * 1.7f) | width(chip_w) | radius(t.rounded(5.0f))
                             | bg(on || hot ? accent : accent.fade(0.12f))).build());
        else
            cells.push_back((h(text_owned("")) | width(chip_w)).build());
        // ends it, from here: on the row the keys or the pointer are on (a click arms it, another ends it)
        {
            const std::uint64_t xid = part_id("tabsx", i);
            const bool show = (on || hot || r.armed) && r.endable() && !r.ending;
            const bool xhot = show && c.hovered(xid);
            Node x = (h(text_owned(show ? "\u00D7" : "") | font(fs * 1.05f) | fg(r.armed ? readable_on(red) : xhot ? red : muted))
                      | center | width(fs * 1.7f) | height(fs * 1.7f) | radius(t.rounded(5.0f)) | bg(r.armed ? red : xhot ? red.fade(0.16f) : paper.fade(0.0f))).build();
            cells.push_back(show ? (h(std::move(x)) | pointer_cursor | role(a11y::Role::button) | label(r.armed ? "end it now" : "end this tab") | id_of_raw(xid)).build() : std::move(x));
        }
        return (h(std::move(cells)) | gap(fs * 0.55f) | align(Align::center) | height(row_h) | width(pct(100)) | pad(0, fs * 0.45f, 0, fs * 0.35f)
                        | bg(r.armed ? red.fade(0.10f) : on ? accent.fade(0.13f) : r.marked ? accent.fade(0.07f) : hot ? mix(paper, ink, 0.06f) : paper.fade(0.0f))
                        | inner_shadow(0.0f, r.armed ? red : on ? accent : paper.fade(0.0f), {2.0f, 0.0f})
                        | opacity(r.ending ? 0.55f : 1.0f)
                        | cursor(verb.empty() ? mayag::CursorShape::arrow : mayag::CursorShape::pointer)
                        | role(a11y::Role::button) | label((verb.empty() ? std::string{} : verb + " ") + r.name + ", " + r.state(m.tab_count())) | id_of_raw(id)).build();
    };
    if (!rows.empty()) {
        // The machine whose rows are at the top has its line above the list, where it stays;
        // each other machine's is in the list, over a card of its rows. Rows far from what
        // is in view are only their height.
        const float seen = pg.scroll.offset.y, view_h = pg.scroll.viewport.y > 0.0f ? pg.scroll.viewport.y : m.size.y;
        const float from = seen - row_h * 6.0f, to = seen + view_h + row_h * 6.0f;
        std::vector<Node> list;
        std::size_t top_group = 0;
        float y = 0.0f;
        for (std::size_t g = 0, past = 0; g < rows.size(); g = past) {
            for (past = g + 1; past < rows.size() && !rows[past].head;) ++past;
            const float top = y, head = g == 0 ? 0.0f : head_h, body = static_cast<float>(past - g) * row_h;
            y += head + body;
            if (seen >= top + head) top_group = g;   // (its own line in the list has gone under the one above: that one says it now)
            if (y < from || top > to) {
                list.push_back(blank(head + body));
                continue;
            }
            if (g > 0) list.push_back(machine_head(rows[g]));
            const auto at = [&](float want) { return g + static_cast<std::size_t>(std::clamp((want - top - head) / row_h, 0.0f, static_cast<float>(past - g))); };
            const std::size_t lo = at(from), hi = std::max(at(to), lo);
            std::vector<Node> card;
            if (lo > g) card.push_back(blank(static_cast<float>(lo - g) * row_h));
            for (std::size_t i = lo; i < hi; ++i) card.push_back(row_node(i));
            if (hi < past) card.push_back(blank(static_cast<float>(past - hi) * row_h));
            list.push_back((v(std::move(card)) | width(pct(100)) | height(body) | radius(t.rounded(8.0f)) | bg(mix(paper, ink, 0.035f)) | border(1.0f, line) | clip).build());
        }
        col.push_back((node(machine_head(rows[top_group])) | width(cw)).build());
        // (its bar stands beside the cards, in the margin)
        const float bar = 12.0f + t.spaced(2);
        using To = App::TabsScroll::Do;
        static constexpr auto bar_id = part_id("tabs.list", part_bar);
        col.push_back((node(scroll_view(c, "tabs.list", pg.scroll, v(std::move(list)) | width(pct(100))).build()) | width(cw + bar) | grow() | shrink() | min_size(0, 0)
                       | on_scroll([](const Scrolled& s) { return App::Msg{App::TabsScroll{.what = To::wheel, .wheel = s.delta}}; })
                       | on_press([](const Pressed& p) { return p.node == bar_id ? std::optional<App::Msg>{App::TabsScroll{.what = To::press, .y = p.local.y}} : std::nullopt; })
                       | on_drag([](const Dragged& d) { return d.node == bar_id ? std::optional<App::Msg>{App::TabsScroll{.what = To::drag, .drag = d.travel}} : std::nullopt; })).build());
    }

    // ── the keys ─────────────────────────────────────────────────────────────
    const auto key = [&](std::string k, std::string what) {
        return (h(h(text_owned(std::move(k)) | font(fs * 0.85f) | monospace | fg(ink.fade(0.8f))) | height(fs * 1.5f) | min_size(fs * 1.5f, 0.0f) | pad(0, fs * 0.35f)
                      | center | radius(t.rounded(4.0f)) | bg(mix(paper, ink, 0.07f)) | border(1.0f, line),
                  text_owned(std::move(what)) | font(fs * 0.9f) | fg(muted))
                | gap(fs * 0.4f) | align(Align::center)).build();
    };
    std::vector<Node> keys;
    const std::string del = chord(m, "del", "\u2326");
    if (armed > 0) {   // asked once: what the second does, and how to take it back
        keys.push_back(key(del, armed == 1 ? std::string{"again: end it"} : "again: end all " + std::to_string(armed)));
        keys.push_back(key("esc", "keep" + std::string{armed == 1 ? " it" : " them"}));
    } else if (marked > 0) {   // marked: what is done is done to all of them
        const std::string n = std::to_string(marked);
        keys.push_back(key("\u23CE", "open " + n + " here"));
        keys.push_back(key(chord(m, "alt \u23CE", "\u2325\u23CE"), "in a new window"));
        keys.push_back(key(chord(m, "ctrl B", "\u2303B"), "to the background"));
        keys.push_back(key(del, "end " + n));
        keys.push_back(key("\u21E5", "mark more"));
        keys.push_back(key("esc", "unmark"));
    } else {
    keys.push_back(key("\u2191\u2193", "move"));
    if (sel >= 0 && !rows[static_cast<std::size_t>(sel)].verb().empty()) {
        const TabRow& r = rows[static_cast<std::size_t>(sel)];
        keys.push_back(key("\u23CE", r.sid != kNoSession && r.where != W::here ? std::string{"take it back"} : r.where == W::unlinked ? "link " + r.machine + ": list its tabs" : r.verb()));
    }
    if (sel >= 0)
        if (const TabRow& r = rows[static_cast<std::size_t>(sel)]; of(r.machine).can > 1)
            keys.push_back(key("\u21E7\u23CE", "all of " + (r.machine.empty() ? std::string{"this computer's"} : r.machine + "'s") + " here"));
    if (sel >= 0)
        if (const TabRow& r = rows[static_cast<std::size_t>(sel)]; windowed(r.machine))
            keys.push_back(key(chord(m, "ctrl \u23CE", "\u2318\u23CE"), r.machine + "'s tabs in a new window"));
    if (sel >= 0) {
        const TabRow& r = rows[static_cast<std::size_t>(sel)];
        if (r.where != W::unlinked) keys.push_back(key("\u21E5", "mark"));
        if (r.tab != 0 && r.where != W::offline && r.where != W::stuck && r.where != W::unlinked) keys.push_back(key(chord(m, "alt \u23CE", "\u2325\u23CE"), "in a new window"));
        if (r.sid != kNoSession && r.where == W::here) keys.push_back(key(chord(m, "ctrl B", "\u2303B"), "to the background"));
        if (r.endable() && !r.ending) keys.push_back(key(del, "end it"));
        if (const std::size_t n = of(r.machine).ends; n > 1) keys.push_back(key(chord(m, "shift del", "\u21E7\u2326"), "end " + (r.machine.empty() ? std::to_string(n) + " in the background" : "all " + std::to_string(n))));
    }
    keys.push_back(key("esc", pg.filter.empty() ? "done" : "clear"));
    }
    if (rows.empty()) col.push_back(spacer().build());
    // (two lines of them, always: the list above does not move when the keys change)
    col.push_back((h(std::move(keys)) | gap(fs * 1.3f) | align(Align::start) | mayag::dsl::wrap | width(pct(100)) | height(std::round(fs * 5.9f)) | pad(fs * 0.6f, 0, fs * 1.0f, 0) | clip).build());

    // ── the preview: the selected tab as it is now ─────────────────────────────────────
    // A tab of this window is drawn from its own screen; any other from its keeper's
    // (TabLook: a look, nothing is taken). The whole screen, scaled to fit: what you
    // would get, before you ask for it.
    const auto preview = [&]() -> Node {
        if (sel < 0) return (v() | width(pw)).build();
        const auto look_of = [&](const TabRow& k) -> const SshModel::TabsPage::Look* {
            for (const auto& l : pg.looks)
                if (l.tab == k.tab && l.address == k.address) return &l;
            return nullptr;
        };
        const TabRow& r = rows[static_cast<std::size_t>(sel)];
        const auto tone = tone_of(r);
        const Session* own = r.sid != kNoSession ? m.session(r.sid) : nullptr;
        const mayag::dsl::TermGrid* grid = nullptr;
        int grid_cols = 0, grid_rows = 0;   // the tab's own size (the grid drawn may be a part of it)
        std::string word;   // in place of a screen, or over a still of one
        bool live = false;
        if (r.where == W::unlinked) {
            word = r.by.empty() ? "\u23CE links it: its tabs are listed here, none is opened" : r.by;
        } else if (r.where == W::here && own != nullptr && own->term) {
            grid = &screen_grid(m, *own);
            live = true;
        } else if (const auto* lk = look_of(r); r.tab != 0 && lk != nullptr) {
            grid = lk->grid.get();
            word = lk->why;
            live = grid != nullptr && word.empty();
        } else if (own != nullptr && own->term && !own->page()) {   // what this window last saw of it, until its keeper says
            grid = &screen_grid(m, *own);
            word = r.where == W::offline ? "its link is down \u00B7 it runs on there" : std::string{};
        } else {
            word = r.where == W::offline ? "its link is down \u00B7 it runs on there" : r.tab != 0 ? "\u2026" : "no keeper holds it";
        }

        const TermTheme th = term_theme_of(m.palette, m.cfg);
        const float inset = fs * 0.75f;
        const float avail_w = pw - 2.0f - inset * 2.0f, avail_h = stacked ? std::max(stack_h - fs * 6.4f, fs * 6.0f) : std::max(m.size.y - fs * 24.0f, fs * 9.0f);
        Node screen;
        std::string showing;   // the part of it shown, when not all of it is
        if (grid != nullptr && grid->cols > 0 && grid->rows > 0) {
            // The terminal's own size when the whole screen fits; smaller, down to a size
            // that still reads; past that, the part of it around the cursor (a screen of
            // 400 columns shrunk to fit says nothing).
            const float least = std::min(m.font_size, std::max(std::round(m.font_size * 0.72f), 8.0f));
            float s = m.font_size;
            auto cm = cell_metrics(m, s);
            for (int k = 0; k < 6 && s > least; ++k) {
                const float f = std::min(avail_w / (static_cast<float>(grid->cols) * cm.cell_w), avail_h / (static_cast<float>(grid->rows) * cm.cell_h));
                if (f >= 1.0f) break;
                s = std::max(std::floor(s * f * 4.0f) / 4.0f, least);
                cm = cell_metrics(m, s);
            }
            const int vc = std::clamp(static_cast<int>(avail_w / cm.cell_w), 1, grid->cols), vr = std::clamp(static_cast<int>(avail_h / cm.cell_h), 1, grid->rows);
            mayag::dsl::TermGrid cut;
            if (vc < grid->cols || vr < grid->rows) {
                cut = detail::cut_grid(*grid, vc, vr);
                showing = std::to_string(vc) + "\u00D7" + std::to_string(vr) + " of it shown";
                grid_cols = grid->cols;
                grid_rows = grid->rows;
                grid = &cut;
            } else {
                grid_cols = grid->cols;
                grid_rows = grid->rows;
            }
            const float gw = static_cast<float>(grid->cols) * cm.cell_w, gh = static_cast<float>(grid->rows) * cm.cell_h;
            const float frame_h = avail_h + inset * 2.0f;   // one height whatever the tab's size: the card does not jump from row to row
            TermViewOptions o{.font_size = s, .line_height = m.cfg.line_height, .cell_width = m.cfg.cell_width, .padding = 0.0f, .origin_x = 0.0f, .origin_y = 0.0f,
                              .focused = false, .cursor_on = true, .veil = live ? 0.0f : 0.45f, .marks = false, .opacity = 0.0f, .family = family_of(m.cfg)};
            o.ligatures = m.cfg.font_ligatures;
            if (m.fonts) o.font_key = m.fonts->generation();
            std::vector<Node> layers;
            layers.push_back((v(node(terminal_view(c, "tabs.preview", *grid, th, o)) | size(gw, gh) | clip) | pad(inset, inset) | width(pct(100)) | height(frame_h)).build());
            if (!word.empty())
                layers.push_back((h(text_owned(word) | font(fs) | fg(ink) | pad(fs * 0.35f, fs * 0.8f) | radius(t.rounded(6.0f)) | bg(paper.fade(0.92f)) | border(1.0f, line))
                                  | center | width(pct(100)) | height(frame_h)).build());
            screen = (z(std::move(layers)) | width(pct(100)) | height(frame_h) | bg(rgb(th.bg)) | clip).build();
        } else {
            screen = (h(text_owned(word) | font(fs) | fg(muted) | ellipsis | min_size(0, 0)) | center | width(pct(100)) | height(avail_h + inset * 2.0f) | pad(0, fs * 1.2f)
                      | bg(rgb(th.bg))).build();
        }

        const auto fact = [&](std::string what, std::string value) {
            return (h(text_owned(std::move(what)) | font(fs * 0.88f) | fg(faint) | width(fs * 4.4f),
                      text_owned(std::move(value)) | font(fs * 0.92f) | monospace | fg(muted) | ellipsis | min_size(0, 0) | grow())
                    | align(Align::center) | width(pct(100)) | height(fs * 1.75f)).build();
        };
        std::vector<Node> facts;
        facts.push_back(fact("shown", r.where == W::unlinked ? std::string{"\u2014"} : r.state(m.tab_count())));
        facts.push_back(fact(r.where == W::unlinked ? "host" : "folder", r.folder.empty() ? std::string{"\u2014"} : r.folder));
        facts.push_back(fact("runs", r.program.empty() ? std::string{"\u2014"} : r.program));
        facts.push_back(fact("size", grid_cols > 0 ? std::to_string(grid_cols) + "\u00D7" + std::to_string(grid_rows) + (showing.empty() ? std::string{} : " \u00B7 " + showing) : std::string{"\u2014"}));
        facts.push_back(fact("on", r.machine.empty() ? (m.env.host_name.empty() ? std::string{"this computer"} : m.env.host_name + " \u00B7 this computer") : r.machine));

        const std::string verb = r.sid != kNoSession && r.where != W::here ? std::string{"take back"} : r.verb();
        const std::uint64_t go_id = part_id("tabsprev", 0);
        const bool hot = c.hovered(go_id);
        std::vector<Node> card;
        std::vector<Node> headc;
        headc.push_back((text_owned(r.where == W::background || r.where == W::offline || r.where == W::unlinked ? "\u25CB" : "\u25CF") | font(fs * 0.8f) | fg(tone)).build());
        headc.push_back((text_owned(r.name) | font(fs * 1.08f) | monospace | semibold | fg(ink) | ellipsis | min_size(0, 0) | grow()).build());
        const bool shown = grid_cols > 0;
        if (shown)
            headc.push_back((h(text_owned(live ? "\u25CF" : "\u25CB") | font(fs * 0.62f) | fg(live ? green : faint),
                               text_owned(live ? "live" : "as it was") | font(fs * 0.85f) | fg(live ? green : faint))
                             | gap(fs * 0.35f) | align(Align::center) | height(fs * 1.45f) | pad(0, fs * 0.6f) | radius(t.rounded(99.0f))
                             | bg(live ? green.fade(0.12f) : mix(paper, ink, 0.07f))).build());
        card.push_back((h(std::move(headc)) | gap(fs * 0.7f) | align(Align::center) | width(pct(100)) | height(fs * 2.9f) | pad(0, fs * 0.95f)).build());
        card.push_back((box() | width(pct(100)) | height(1.0f) | bg(line)).build());
        card.push_back(std::move(screen));
        if (stacked)   // under the list: the screen and whose it is; enter does the rest
            return (v(v(std::move(card)) | width(pct(100)) | radius(t.rounded(10.0f)) | bg(mix(paper, ink, 0.035f)) | border(1.0f, line) | clip)
                    | width(pw) | height(stack_h) | pad(fs * 0.6f, 0, 0, 0)).build();
        card.push_back((box() | width(pct(100)) | height(1.0f) | bg(line)).build());
        card.push_back((v(std::move(facts)) | width(pct(100)) | pad(fs * 0.55f, fs * 0.95f, fs * 0.35f, fs * 0.95f)).build());
        if (!verb.empty())
            card.push_back((v(h(text_owned(verb) | font(fs) | semibold | fg(readable_on(accent)), text_owned("\u23CE") | font(fs * 0.85f) | fg(readable_on(accent).fade(0.8f)))
                              | gap(fs * 0.5f) | center | width(pct(100)) | height(fs * 2.3f) | radius(t.rounded(6.0f)) | bg(hot ? mix(accent, ink, 0.12f) : accent)
                              | pointer_cursor | role(a11y::Role::button) | label(verb + " " + r.name) | id_of_raw(go_id))
                            | width(pct(100)) | pad(fs * 0.2f, fs * 0.95f, fs * 0.95f, fs * 0.95f)).build());
        return (v(v(std::move(card)) | width(pct(100)) | radius(t.rounded(10.0f)) | bg(mix(paper, ink, 0.035f)) | border(1.0f, line) | clip)
                | width(pw) | height(m.size.y) | pad(fs * 1.75f, 0, 0, 0)).build();
    };

    if (stacked) return (h(v(v(std::move(col)) | width(cw) | height(m.size.y - stack_h), preview()) | width(cw) | height(m.size.y)) | pad(0, side) | size(m.size.x, m.size.y) | bg(paper) | clip).build();
    if (!wide) return (h(v(std::move(col)) | width(cw) | height(m.size.y)) | pad(0, side) | size(m.size.x, m.size.y) | bg(paper) | clip).build();
    return (h(v(std::move(col)) | width(cw) | height(m.size.y), preview()) | gap(gutter) | pad(0, side) | size(m.size.x, m.size.y) | bg(paper) | clip).build();
}

}  // namespace hand::view

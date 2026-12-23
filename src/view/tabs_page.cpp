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
    const auto accent = rgb(m.palette.ansi[4]), green = rgb(m.palette.ansi[2]), amber = rgb(m.palette.ansi[3]);
    const auto muted = ink.fade(0.62f), faint = ink.fade(0.42f), line = mix(paper, ink, 0.12f);
    const float fs = t.type_at(t.font_size, Tier::small);
    const float row_h = std::round(fs * 2.5f), head_h = std::round(fs * 3.1f);
    const float cw = std::clamp(m.size.x - fs * 3.0f, 120.0f, fs * 78.0f), side = std::max((m.size.x - cw) * 0.5f, 0.0f);

    const std::vector<TabRow> rows = tab_rows(m);
    const auto& pg = m.ssh.tabs_page;
    const int sel = rows.empty() ? -1 : std::clamp(pg.sel, 0, static_cast<int>(rows.size()) - 1);
    using W = TabRow::Where;

    // ── the head: what this is, how much of it, what narrows it ──────────────
    std::size_t machines = 0, shown_here = 0, tabs = 0;
    for (const TabRow& r : rows) {
        if (r.where == W::unlinked) continue;   // (a machine to link, not a tab)
        machines += r.head ? 1 : 0;
        shown_here += r.where == W::here ? 1 : 0;
        ++tabs;
    }
    std::string count = std::to_string(tabs) + (tabs == 1 ? " tab" : " tabs");
    if (machines > 1) count += " \u00B7 " + std::to_string(machines) + " machines";
    if (shown_here < tabs && shown_here > 0) count += " \u00B7 " + std::to_string(shown_here) + " in this window";
    std::vector<Node> col;
    col.push_back((h(text_owned("Tabs") | font(fs * 1.55f) | semibold | fg(ink), spacer(),
                     text_owned(std::move(count)) | font(fs) | fg(muted))
                   | align(Align::end) | width(pct(100)) | pad(fs * 1.6f, 0, fs * 0.35f, 0)).build());
    if (pg.filter.empty())
        col.push_back((text_owned("every tab that runs, here and on the machines this one reaches \u00B7 type to narrow, or a host's name to link it")
                       | font(fs) | fg(faint) | ellipsis | width(pct(100)) | pad(0, 0, fs * 0.5f, 0)).build());
    else
        col.push_back((h(text_owned("narrowed to") | font(fs) | fg(faint),
                         text_owned(pg.filter) | font(fs) | monospace | fg(ink) | pad(fs * 0.1f, fs * 0.45f) | radius(t.rounded(4.0f))
                             | bg(accent.fade(0.16f)) | border(1.0f, accent.fade(0.5f)),
                         text_owned("\u232B erases \u00B7 esc clears") | font(fs * 0.9f) | fg(faint))
                       | gap(fs * 0.5f) | align(Align::center) | width(pct(100)) | pad(0, 0, fs * 0.5f, 0)).build());

    // ── the rows: as many as fit, the selected one among them ────────────────
    const float used = fs * (1.6f + 1.55f * 1.3f + 0.35f + 1.3f + 0.5f) + fs * 3.2f;   // head above, the keys below
    const float room = std::max(m.size.y - used, row_h * 3.0f);
    const auto tall = [&](std::size_t i) { return row_h + (rows[i].head ? head_h : 0.0f); };
    std::size_t first = 0;
    if (sel >= 0) {
        float hgt = 0.0f;
        for (std::size_t i = 0; i <= static_cast<std::size_t>(sel); ++i) hgt += tall(i);
        while (hgt > room && first < static_cast<std::size_t>(sel)) hgt -= tall(first++);
    }
    std::size_t end = first;
    for (float hgt = 0.0f; end < rows.size() && hgt + row_h <= room; ++end) hgt += row_h + (rows[end].head || end == first ? head_h : 0.0f);
    end = std::max(end, std::min(first + 1, rows.size()));

    // a machine's rows, as listed: where they start, how many are tabs, how many of those
    // could come here, and whether its hand is too old to hand one over
    struct Of { std::size_t first = 0, tabs = 0, can = 0; bool stuck = false; };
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
        }
        return o;
    };
    // another machine, linked, with tabs: they can have a window of their own
    const auto windowed = [&](const std::string& machine) {
        if (machine.empty() || of(machine).tabs == 0) return false;
        const auto p = m.ssh.places.find(machine);
        return p != m.ssh.places.end() && p->second.now.state == kept::PlaceNow::State::up;
    };
    const auto head_chip = [&](std::uint64_t id, std::string label_) {
        const bool hot = c.hovered(id);
        return (h(text_owned(std::move(label_)) | font(fs * 0.88f) | fg(hot ? readable_on(accent) : accent))
                | center | height(fs * 1.55f) | pad(0, fs * 0.7f) | radius(t.rounded(5.0f)) | bg(hot ? accent : accent.fade(0.12f))
                | pointer_cursor | role(a11y::Role::button) | id_of_raw(id)).build();
    };
    const auto machine_head = [&](const TabRow& r, std::size_t) {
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
            cells.push_back(head_chip(part_id("tabsup", o.first), m.ssh.installing.contains(r.machine) ? "updating hand there\u2026" : "update hand there"));
        if (o.can > 1) cells.push_back(head_chip(part_id("tabsall", o.first), (r.machine.empty() ? "bring all " : "open all ") + std::to_string(o.can) + " here"));
        if (windowed(r.machine)) cells.push_back(head_chip(part_id("tabswin", o.first), n == 1 ? "in a new window" : "all in a new window"));
        if (n > 0) cells.push_back((text_owned(std::to_string(n) + (n == 1 ? " tab" : " tabs")) | font(fs * 0.9f) | fg(faint)).build());
        return (h(std::move(cells))
                | gap(fs * 0.7f) | align(Align::end) | width(pct(100)) | height(head_h) | pad(0, fs * 0.6f, fs * 0.45f, fs * 0.6f)).build();
    };

    if (rows.empty()) {
        col.push_back((v(text_owned(pg.filter.empty() ? std::string{"no tab runs"} : "no tab matches \u201C" + pg.filter + "\u201D") | font(fs * 1.1f) | fg(muted))
                       | center | width(pct(100)) | height(row_h * 4.0f)).build());
    }
    std::vector<Node> card;
    const auto flush = [&] {
        if (card.empty()) return;
        col.push_back((v(std::move(card)) | width(pct(100)) | radius(t.rounded(8.0f)) | bg(mix(paper, ink, 0.035f)) | border(1.0f, line) | clip).build());
        card.clear();
    };
    for (std::size_t i = first; i < end; ++i) {
        const TabRow& r = rows[i];
        if (r.head || i == first) {
            flush();
            col.push_back(machine_head(r, i));
        }
        const std::uint64_t id = part_id("tabsp", i);
        const bool on = static_cast<int>(i) == sel, hot = c.hovered(id);
        const auto tone = r.where == W::here ? green : r.where == W::background || r.where == W::offline || r.where == W::unlinked ? muted : r.where == W::lent || r.where == W::third ? amber : accent;
        const std::string verb = r.verb();
        std::vector<Node> cells;
        cells.push_back((text_owned(r.where == W::background || r.where == W::offline || r.where == W::unlinked ? "\u25CB" : "\u25CF") | font(fs * 0.8f) | fg(tone)).build());
        cells.push_back((text_owned(r.name) | font(fs) | monospace | fg(ink) | ellipsis | min_size(0, 0) | max_size(fs * 20.0f, 1e4f)).build());
        cells.push_back((text_owned(r.folder) | font(fs * 0.9f) | monospace | fg(faint) | ellipsis | min_size(0, 0) | grow()).build());
        cells.push_back((text_owned(r.state(m.tab_count())) | font(fs * 0.9f) | fg(r.where == W::stuck ? faint : tone) | ellipsis | min_size(0, 0)).build());
        // (one width for every action: the column of where each is lines up)
        const float chip_w = fs * 7.4f;
        if (!verb.empty())
            cells.push_back((h(text_owned(r.sid != kNoSession && r.where != W::here ? std::string{"take back"} : verb) | font(fs * 0.9f) | fg(on || hot ? readable_on(accent) : accent),
                               text_owned(on ? "\u23CE" : "") | font(fs * 0.8f) | fg(readable_on(accent).fade(0.8f)))
                             | gap(on ? fs * 0.4f : 0.0f) | center | height(fs * 1.7f) | width(chip_w) | radius(t.rounded(5.0f))
                             | bg(on || hot ? accent : accent.fade(0.12f))).build());
        else
            cells.push_back((h(text_owned("")) | width(chip_w)).build());
        card.push_back((h(std::move(cells)) | gap(fs * 0.8f) | align(Align::center) | height(row_h) | width(pct(100)) | pad(0, fs * 0.8f)
                        | bg(on ? accent.fade(0.13f) : hot ? mix(paper, ink, 0.06f) : paper.fade(0.0f))
                        | inner_shadow(0.0f, on ? accent : paper.fade(0.0f), {2.0f, 0.0f})
                        | cursor(verb.empty() ? mayag::CursorShape::arrow : mayag::CursorShape::pointer)
                        | role(a11y::Role::button) | label((verb.empty() ? std::string{} : verb + " ") + r.name + ", " + r.state(m.tab_count())) | id_of_raw(id)).build());
    }
    flush();
    if (first > 0 || end < rows.size()) {
        std::string more;
        if (first > 0) more = "\u2191 " + std::to_string(first) + " above";
        if (end < rows.size()) more += (more.empty() ? "" : "  \u00B7  ") + std::string{"\u2193 "} + std::to_string(rows.size() - end) + " below";
        col.push_back((text_owned(std::move(more)) | font(fs * 0.9f) | fg(faint) | pad(fs * 0.5f, fs * 0.6f, 0, fs * 0.6f)).build());
    }

    // ── the keys ─────────────────────────────────────────────────────────────
    const auto key = [&](std::string k, std::string what) {
        return (h(h(text_owned(std::move(k)) | font(fs * 0.85f) | monospace | fg(ink.fade(0.8f))) | height(fs * 1.5f) | min_size(fs * 1.5f, 0.0f) | pad(0, fs * 0.35f)
                      | center | radius(t.rounded(4.0f)) | bg(mix(paper, ink, 0.07f)) | border(1.0f, line),
                  text_owned(std::move(what)) | font(fs * 0.9f) | fg(muted))
                | gap(fs * 0.4f) | align(Align::center)).build();
    };
    std::vector<Node> keys;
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
    keys.push_back(key("esc", pg.filter.empty() ? "done" : "clear"));
    col.push_back(spacer().build());
    col.push_back((h(std::move(keys)) | gap(fs * 1.3f) | align(Align::center) | mayag::dsl::wrap | width(pct(100)) | pad(fs * 0.6f, 0, fs * 1.0f, 0)).build());

    return (h(v(std::move(col)) | width(cw) | height(m.size.y)) | pad(0, side) | size(m.size.x, m.size.y) | bg(paper) | clip).build();
}

}  // namespace hand::view

// hand::view — what floats over the whole window.
//
//   term_dialog     paste guard / close / quit (dialog.cpp: built while asking, kept while it fades)
//   term_search     the scrollback search bar
//   resize_hud, toasts, hint_bar

#include "view.hpp"

#include <mayag/widget/context_menu.hpp>
#include <mayag/widget/hud.hpp>
#include <mayag/widget/resize_hud.hpp>
#include <mayag/widget/term_search.hpp>
#include <mayag/widget/terminal/overlays.hpp>
#include <mayag/widget/toast.hpp>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {

/// Arrange mode's toolbar, along the bottom: a line that says how the mouse
/// moves panes, and a button for every action, each with its key -- click
/// it, or learn the key from it.
void arrange_bar(const Ctx& c, const Model& m) {
    const float a = m.arrange.t;
    if (a <= 0.003f || m.tab().page()) return;
    const Theme& t = c.theme;
    const auto accent = rgb(m.palette.ansi[4]), danger = rgb(m.palette.ansi[1]);
    const auto paper = rgb(m.palette.bg), ink = rgb(m.palette.fg);
    const float fs = t.type_at(t.font_size, Tier::small);
    const std::vector<Action> acts = arrange_actions(m);
    std::vector<Node> groups, row;
    std::string section;
    const auto flush = [&] {
        if (row.empty()) return;
        std::vector<Node> g;
        if (!section.empty())
            g.push_back((text_owned(section) | font(fs * 0.78f) | semibold | tracking(0.6f) | fg(ink.fade(0.45f * a))).build());
        g.push_back((h(std::move(row)) | gap(4.0f) | align(Align::center)).build());
        groups.push_back((v(std::move(g)) | gap(3.0f)).build());
        row.clear();
    };
    for (std::size_t k = 0; k < acts.size(); ++k) {
        const Action& x = acts[k];
        if (!x.section.empty() || k + 1 == acts.size()) {   // a new group (and "Done" stands alone)
            flush();
            section = x.section;
        }
        const std::uint64_t id = part_id("arrange", k);
        const bool hot = x.enabled && c.hovered(id);
        const auto tone = x.danger ? danger : accent;
        const float alpha = (x.enabled ? 1.0f : 0.38f) * a;
        const bool done = k + 1 == acts.size();
        auto key = (h(text_owned(x.keys) | font(fs * 0.85f) | monospace | semibold | fg((done || hot ? readable_on(tone) : tone).fade(alpha)))
                    | height(fs * 1.5f) | min_size(fs * 1.5f, 0.0f) | pad(0, fs * 0.35f) | center | radius(t.rounded(4.0f))
                    | bg((done || hot ? tone : tone.fade(0.14f)).fade(alpha)));
        auto word = text_owned(x.label) | font(fs) | fg((x.danger ? danger : ink).fade(0.9f * alpha));
        row.push_back((h(std::move(key), std::move(word)) | gap(fs * 0.45f) | align(Align::center) | pad(fs * 0.3f, fs * 0.55f)
                       | radius(t.rounded(7.0f)) | bg(hot ? tone.fade(0.16f * a) : mix(paper, ink, 0.05f).fade(0.0f))
                       | border(1.0f, hot ? tone.fade(0.6f * a) : mix(paper, ink, 0.18f).fade(a))
                       | cursor(x.enabled ? mayag::CursorShape::pointer : mayag::CursorShape::arrow)
                       | role(a11y::Role::button) | label(x.label) | disabled(!x.enabled) | id_of_raw(id)).build());
    }
    flush();
    const std::string how = !m.split()            ? "Split this pane to start \u00b7 or drag a tab down onto the terminal"
                          : m.tab_count() > 1     ? "Drag a pane onto another to move it \u00b7 its middle swaps them \u00b7 the tab bar makes it a tab"
                                                  : "Drag a pane onto another to move it \u00b7 drop it in the middle to swap them";
    auto title = (h(text_owned("ARRANGE") | font(fs * 0.85f) | semibold | tracking(0.8f) | fg(readable_on(accent).fade(a))
                    | pad(fs * 0.2f, fs * 0.5f) | radius(t.rounded(4.0f)) | bg(accent.fade(a)),
                  text_owned(how) | font(fs) | fg(ink.fade(0.75f * a)) | ellipsis)
                  | gap(fs * 0.7f) | align(Align::center));
    Node bar = (v(std::move(title), h(std::move(groups)) | gap(fs * 1.1f) | align(Align::end) | mayag::dsl::wrap)
                | gap(fs * 0.7f) | pad(fs * 0.8f, fs * 1.0f) | radius(t.rounded(12.0f))
                | bg(mix(paper, ink, 0.06f).fade(0.97f * a)) | border(1.0f, mix(paper, ink, 0.2f).fade(a))
                | shadow(28.0f, colors::black.fade(0.35f * a), {0.0f, 8.0f}) | max_size(std::max(m.win.x - 32.0f, 200.0f), m.win.y)
                | opacity(a) | translate(0.0f, (1.0f - a) * 14.0f) | id_of("arrange.bar")).build();
    // bottom left, clear of the edge: placed past the corner, the overlay is slid back on screen
    c.overlay(Overlay{.content = (v(std::move(bar)) | pad(0.0f, 0.0f, 16.0f, 16.0f)).build(), .id = node_id("arrange.keys"),
                      .placement = Placement::cursor, .dismiss = Dismiss::never, .offset = 0.0f, .layer = 6,
                      .at = Vec2{0.0f, m.win.y}});
}

/// The right-click menu: what a pane or a tab can do, each with its key.
void menu(const Ctx& c, const Model& m) {
    if (!m.menu.open) return;
    std::vector<MenuItem> items;
    for (const Action& x : menu_actions(m))
        items.push_back(MenuItem{.label = x.label, .shortcut = x.keys, .separator = x.separator,
                                 .enabled = x.enabled, .danger = x.danger, .section = x.section});
    if (items.empty()) return;
    context_menu(c, "menu", items, m.menu.at);
}

/// A torn tab (or a pane in hand) follows the pointer: its name, how many
/// shells come with it, and what letting go will do. A tab still on the strip,
/// being dragged: where to take it to split.
void torn_tab(const Ctx& c, const Model& m) {
    const auto accent = rgb(m.palette.ansi[4]), danger = rgb(m.palette.ansi[1]);
    static constexpr const char* sides[] = {"left of", "right of", "above", "below"};
    const auto place = [&](const std::vector<HudSeg>& segs, std::string tag, Color<Srgb> tone, Vec2 at) {
        Node chip = (node(hud_chip(c, segs, {.tag = std::move(tag), .tone = tone})) | shadow(16.0f, colors::black.fade(0.3f), {0.0f, 5.0f})).build();
        c.overlay(Overlay{.content = std::move(chip), .id = node_id("tab.torn"), .placement = Placement::cursor,
                          .dismiss = Dismiss::never, .offset = 0.0f, .layer = 30, .at = at + Vec2{14.0f, 16.0f}, .passthrough = true});
    };
    const auto name_of = [&](const Session& se) {
        std::string name = !se.name.empty() ? se.name : !fg_process(se).empty() ? fg_process(se) : se.title.empty() ? "shell" : se.title;
        if (name.size() > 32) name = name.substr(0, 31) + "\u2026";
        return name;
    };
    // a pane in hand
    if (m.arrange.hold && m.arrange.hold->moving) {
        const PaneHold& hd = *m.arrange.hold;
        const Session* se = m.session(hd.sid);
        if (!se) return;
        std::vector<HudSeg> segs{{name_of(*se), {}, true}};
        const Session* into = hd.dock ? m.session(hd.dock->into) : nullptr;
        if (hd.to_strip) segs.push_back({"\u2192 a tab of its own", accent, true});
        else if (!hd.dock || !into) segs.push_back({"onto a pane \u00b7 or the tab bar for a new tab", c.theme.text_secondary});
        else if (hd.dock->swap) segs.push_back({"\u21c4 swap with " + name_of(*into), accent, true});
        else if (!hd.dock->room) segs.push_back({"too small to share", danger});
        else segs.push_back({std::string{"\u2192 "} + sides[static_cast<int>(hd.dock->side)] + " " + name_of(*into), accent, true});
        const bool bad = hd.dock && !hd.dock->room && !hd.dock->swap;
        place(segs, "PANE", bad ? danger : accent, hd.at);
        return;
    }
    // a tab dragged along the strip, not torn yet: say it can be
    if (!m.strip.tear) {
        if (m.strip.drag_tab < 0 || m.tab_count() < 2 || m.tab().page() || m.strip.drag_at.y < 0.0f) return;
        if (std::fabs(m.strip.drag_shift) + std::fabs(m.strip.drag_dx) < 12.0f) return;   // a press, not a drag yet
        place({{m.cfg.tab_bottom ? "\u2191 pull it onto the terminal to split" : "\u2193 pull it onto the terminal to split", c.theme.text_secondary}}, "TAB", accent, m.strip.drag_at);
        return;
    }
    const Session* se = m.session(m.strip.tear->sid);
    if (!se) return;
    const auto& d = m.strip.tear->dock;
    const std::size_t n = 1 + se->panes.size();
    std::vector<HudSeg> segs{{name_of(*se), {}, true}};
    if (n > 1) segs.push_back({std::to_string(n) + " panes", c.theme.text_secondary});
    const Session* into = d ? m.session(d->into) : nullptr;
    if (!d) segs.push_back({"drop on a pane \u00b7 back to the strip to cancel", c.theme.text_secondary});
    else if (!d->room) segs.push_back({"too small to share", danger});
    else segs.push_back({std::string{"\u2192 "} + sides[static_cast<int>(d->side)] + (into ? " " + name_of(*into) : std::string{}), accent, true});
    const bool ok = d && d->room;
    place(segs, ok ? "DOCK" : "TAB", d && !d->room ? danger : accent, m.strip.drag_at);
}

}  // namespace

void overlays(const Ctx& c, const Model& m) {
    const Session& se = m.tab();
    arrange_bar(c, m);
    torn_tab(c, m);
    menu(c, m);

    if (se.search_open && !se.page())
        term_search(c, "search", node_id("term"), se.search_query, false, false,
                    static_cast<int>(se.term->search_current()) - 1, static_cast<int>(se.term->search_count()));
    if (m.hud_up && !se.page())
        resize_hud(c, "hud", se.term->cols(), se.term->rows(),
                   std::to_string(static_cast<int>(m.size.x)) + "\u00D7" + std::to_string(static_cast<int>(m.size.y)) + "px");
    if (m.toast.card)   // it leaves by ToastExpired
        toasts(c, "toasts", {*m.toast.card}, m.area);
    if (se.hint && !se.page()) hint_bar(c, "hint.tip", {.count = se.hint->hints.size(), .typed = se.hint->typed, .font_size = m.font_size, .y = m.area.y - 40.0f});
    dialog(c, m);
}

}  // namespace hand::view

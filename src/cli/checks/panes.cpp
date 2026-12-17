// hand::cli::checks — panes: split, focus, resize, zoom, close; and the
// selection holding still under output.

#include "suites.hpp"

#include "../../app/detail.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace hand::cli::checks {

using namespace mayag;

void panes([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    using K = mayag::Key;
    const Mods cs{.shift = true, .ctrl = true};
    const auto settle = [&] { for (int i = 0; i < 60; ++i) rt.tick(); };
    const auto& m = [&]() -> const hand::App::Model& { return rt.model(); };
    rt.window().drive_frames(true);   // the slides and fades advance by frames, as on screen
    rt.window().resize(size);
    settle();
    const auto text_of = [&](const hand::Session& s) {
        std::string t;
        for (const auto& l : s.term->snapshot().lines) for (const auto& c : l.cells) t += c.text;
        return t;
    };
    const float area_w = m().area.x;
    const int cols0 = m().tab().term->cols();
    const hand::SessionId first = m().tab().sid;
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[2J\x1b[HLEFT-PANE"}}});

    // ── split beside ──
    rt.press_key(K::e, cs);
    settle();
    ok(m().split() && m().tab().panes.size() == 1 && m().tab().sid != first,
       "ctrl+shift+e splits the tab: a new shell beside, and it has the keys");
    const hand::SessionId second = m().tab().sid;
    const hand::Session* left = m().session(first);
    ok(left && std::fabs(m().size.x - area_w * 0.5f) < 2.0f && m().pane.origin.x > area_w * 0.45f,
       "...the new pane takes the right half, the old the left");
    ok(left && left->term->cols() < cols0 * 0.6 && m().tab().term->cols() < cols0 * 0.6 && left->term->cols() > 10,
       "...and each shell is sized to its own half");
    ok(m().tab().layout.shown == m().tab().layout.ratio, "...the split slid open and settled");
    {
        const auto term = rt.node_rect(dsl::node_id("term"));
        const auto other = rt.node_rect(dsl::node_id("pane." + std::to_string(first.get())));
        ok(term && other && term->left() >= area_w * 0.45f && other->right() <= area_w * 0.55f,
           "both panes are drawn: the focused one live on the right, the other on the left");
    }
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[2J\x1b[HRIGHT-PANE"}}});
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\r\nLEFT-MORE"}, first}});
    settle();
    ok(text_of(m().tab()).find("RIGHT-PANE") != std::string::npos && text_of(*m().session(first)).find("LEFT-MORE") != std::string::npos &&
           text_of(m().tab()).find("LEFT") == std::string::npos,
       "output reaches each pane's own screen");
    ok(!m().session(first)->unread, "...and a visible pane's output is not 'unread'");
    {   // another tab: whole, and back to the split one as it was
        const std::size_t tabs0 = m().tab_count();
        rt.press_key(K::t, cs);
        settle();
        ok(m().tab_count() == tabs0 + 1 && !m().split() && std::fabs(m().size.x - m().area.x) < 1.0f && m().tab().term->cols() == cols0,
           "a new tab beside a split one has the whole width");
        rt.press_key(K::w, cs);
        settle();
        ok(m().tab_count() == tabs0 && m().split() && m().tab().sid == second && std::fabs(m().size.x - area_w * 0.5f) < 2.0f &&
               m().session(first)->term->cols() < cols0 * 0.6,
           "...and closing it brings back the split tab, its panes as they were");
    }

    // ── focus ──
    {
        const float top = hand::detail::area_top(m());
        rt.window().click(Vec2{area_w * 0.25f, top + 40.0f});
        settle();
        ok(m().tab().sid == first && m().split() && m().tab().panes.front().sid == second, "a click in the other pane focuses it");
    }
    rt.press_key(K::right, Mods{.ctrl = true, .alt = true});
    settle();
    ok(m().tab().sid == second, "ctrl+alt+right moves to the pane on the right");

    // ── split below, and move between rows ──
    rt.press_key(K::o, cs);
    settle();
    const hand::SessionId third = m().tab().sid;
    ok(m().tab().panes.size() == 2 && third != second && m().pane.origin.y > 10.0f && m().pane.origin.x > area_w * 0.45f,
       "ctrl+shift+o splits the focused pane: the new one below it");
    rt.press_key(K::up, Mods{.ctrl = true, .alt = true});
    settle();
    ok(m().tab().sid == second, "ctrl+alt+up moves to the pane above");
    rt.press_key(K::left, Mods{.ctrl = true, .alt = true});
    settle();
    ok(m().tab().sid == first, "ctrl+alt+left moves to the left column");

    // ── a divider dragged ──
    {
        const int before = m().tab().term->cols();
        const auto d = rt.node_rect(dsl::part_id("panes", 0));
        ok(d.has_value(), "the dividers are on screen, each a handle");
        if (d) {
            const Vec2 a{d->center().x, d->top() + d->size.y * 0.25f};   // clear of the junction with the right column's divider
            rt.window().push(mayag::MouseMove{a, {}, {}});
            rt.window().push(mayag::MouseDown{a, mayag::MouseButton::left, {}, 1});
            rt.tick();
            for (int i = 1; i <= 6; ++i) { rt.window().push(mayag::MouseMove{a + Vec2{20.0f * static_cast<float>(i), 0.0f}, {}, {}}); rt.tick(); }
            rt.window().push(mayag::MouseUp{a + Vec2{120.0f, 0.0f}, mayag::MouseButton::left, {}});
            settle();
        }
        ok(m().tab().sid == first && m().tab().term->cols() > before + 8 && !m().pane_drag,
           "dragging the divider widens the left pane (and its shell's grid), and the press focused nothing");
    }
    rt.press_key(K::left, Mods{.shift = true, .ctrl = true, .alt = true});
    settle();
    const int narrowed = m().tab().term->cols();
    ok(narrowed < m().area.x, "ctrl+alt+shift+left moves the divider back");

    // ── zoom ──
    rt.press_key(K::enter, cs);
    settle();
    ok(m().tab().zoomed && std::fabs(m().size.x - m().area.x) < 1.0f && std::fabs(m().size.y - m().area.y) < 1.0f,
       "ctrl+shift+enter zooms the pane to the whole tab");
    rt.press_key(K::enter, cs);
    settle();
    ok(!m().tab().zoomed && m().size.x < m().area.x * 0.9f && m().tab().term->cols() == narrowed, "...and back");

    // ── close ──
    rt.send(hand::App::Msg{hand::App::Exited{0, third}});   // its shell exits
    settle();
    ok(m().tab().panes.size() == 1 && !m().session(third) && m().tab().sid == first,
       "a pane whose shell exits closes alone; the others keep their place and focus");
    const auto right = m().session(second);
    ok(right && right->term->rows() == m().tab().term->rows(), "...and its neighbour takes its room");
    rt.press_key(K::w, cs);
    settle();
    ok(!m().split() && m().tab().sid == second && std::fabs(m().size.x - m().area.x) < 1.0f && m().tab().layout.empty(),
       "ctrl+shift+w closes the focused pane; the last one fills the tab again");
    ok(m().tab().term->cols() == cols0, "...its shell back at the tab's full width");

    // ── splitting a pane too small refuses, with a word ──
    {
        const auto serial = m().toast.serial;
        rt.window().resize(Vec2{200.0f, size.y});
        settle();
        rt.press_key(K::e, cs);
        settle();
        ok(!m().split() && m().toast.serial != serial, "a pane too narrow for two is not split (and says so)");
        rt.window().resize(size);
        settle();
    }

    // ── selection.follow_output: off (the default), the view holds on a selection ──
    {
        std::string fill = "\x1b[2J\x1b[H";
        for (int i = 0; i < 80; ++i) fill += "line " + std::to_string(i) + "\r\n";
        rt.send(hand::App::Msg{hand::App::Output{fill}});
        settle();
        auto& t = *m().tab().term;
        const int row = 3;
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[row](hand::App::Model& mm) {
            mm.tab().term->select_begin(0, row, 3);   // a whole line
        }}});
        const std::string picked = t.selection_text();
        std::string more;
        for (int i = 0; i < 6; ++i) more += "new " + std::to_string(i) + "\r\n";
        rt.send(hand::App::Msg{hand::App::Output{more}});
        settle();
        ok(!m().cfg.sel_follow && t.has_selection() && t.selection_text() == picked && t.scroll_offset() == 6 && m().tab().new_below >= 6,
           "with text selected, new output leaves the view (and the selection) where they are");
        rt.send(hand::App::Msg{hand::App::SelectClear{}});
        rt.send(hand::App::Msg{hand::App::ScrollLive{}});
        settle();
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[row](hand::App::Model& mm) {
            mm.cfg.sel_follow = true;
            mm.tab().term->select_begin(0, row, 3);
        }}});
        rt.send(hand::App::Msg{hand::App::Output{more}});
        settle();
        ok(t.scroll_offset() == 0, "...and with selection.follow_output on, the view follows the output");
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) { mm.cfg.sel_follow = false; }}});
        rt.send(hand::App::Msg{hand::App::SelectClear{}});
        settle();
    }
    // the next suite starts on a clean screen and no history, as it would have
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[3J\x1b[2J\x1b[H"}}});
    settle();
    rt.window().drive_frames(false);
}

}  // namespace hand::cli::checks

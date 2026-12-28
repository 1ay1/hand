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
    const int wide = m().tab().term->cols();
    rt.press_key(K::left, Mods{.shift = true, .ctrl = true, .alt = true});
    settle();
    const int narrowed = m().tab().term->cols();
    ok(narrowed < wide, "ctrl+alt+shift+left moves the divider back");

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

    // ── shells move between tabs and places, alive ──
    {
        const std::size_t tabs0 = m().tab_count();
        const hand::SessionId a = m().tab().sid;
        rt.press_key(K::t, cs);
        settle();
        const hand::SessionId b = m().tab().sid;
        rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[2J\x1b[HTAB-B"}}});
        settle();
        const bool b_pty = static_cast<bool>(m().session(b)->pty);
        rt.press_key(K::j, cs);   // join: the tab used last comes in beside
        settle();
        ok(m().tab_count() == tabs0 && m().split() && m().tab().sid == a && m().session(b) && m().tab().panes.size() == 1,
           "ctrl+shift+j joins the last tab in as a split, its shell focused");
        ok(m().session(b) && static_cast<bool>(m().session(b)->pty) == b_pty, "...its shell travels with it (the same pty)");
        ok(m().session(b) && text_of(*m().session(b)).find("TAB-B") != std::string::npos, "...their screens intact");
        ok(m().tab().layout.shown == m().tab().layout.ratio, "...and the split settled");
        rt.press_key(K::b, cs);   // break: the pane out to a tab of its own
        settle();
        ok(m().tab_count() == tabs0 + 1 && !m().split() && m().tab().sid == a && m().tab().term->cols() == cols0,
           "ctrl+shift+b breaks the pane out into its own tab, at full width");
        const auto bt = m().tab_of(b);
        rt.press_key(static_cast<K>(static_cast<int>(K::n1) + static_cast<int>(bt.value_or(0))), Mods{.shift = true, .alt = true});
        settle();
        ok(m().tab_count() == tabs0 && m().split() && m().tab().sid == a && m().tab_of(b) == m().tab_of(a),
           "alt+shift+n sends the pane into tab n, beside its focused pane");

        // arrange mode: keys move panes, nothing reaches a shell
        rt.press_key(K::a, cs);
        settle();
        ok(m().arrange.open && m().arrange.t == 1.0f, "ctrl+shift+a opens arrange mode");
        const auto first_leaf = [&] { return m().tab().layout.kids.empty() ? hand::kNoSession : m().tab().layout.kids[0].sid; };
        const hand::SessionId lead = first_leaf();
        rt.press_key(K::r, {});
        settle();
        ok(first_leaf() != lead && m().tab().sid == a, "...r rotates the panes; the focus stays with its shell");
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) { mm.tab().layout.ratio = mm.tab().layout.shown = 0.3f; }}});
        rt.press_key(K::equal, {});
        settle();
        ok(std::fabs(m().tab().layout.ratio - 0.5f) < 0.01f && m().tab().layout.shown == m().tab().layout.ratio, "...= evens the panes out");
        const bool across = m().tab().layout.across;
        rt.press_key(K::f, {});
        settle();
        ok(m().tab().layout.across != across, "...f turns the split");
        rt.press_key(K::f, {});
        settle();
        const std::size_t tabs_now = m().tab_count();
        rt.press_key(K::q, {});
        settle();
        ok(m().arrange.open && m().tab().input.empty() && m().tab_count() == tabs_now, "...and no key reaches the shell");
        rt.press_key(K::escape, {});
        settle();
        ok(!m().arrange.open && m().arrange.t == 0.0f, "...esc leaves it");

        // a tab torn off the strip and dropped on a pane's right edge docks there
        rt.press_key(K::b, cs);
        settle();
        const auto torn = m().tab_of(a);
        const auto chip = torn ? rt.node_rect(dsl::part_id("tabs", *torn)) : std::nullopt;
        ok(m().tab_count() == tabs0 + 1 && chip.has_value(), "(broken out again: two tabs on the strip)");
        if (chip) {
            const Vec2 pc = chip->center();
            rt.window().push(mayag::MouseMove{pc, {}, {}});
            rt.tick();
            rt.window().push(mayag::MouseDown{pc, mayag::MouseButton::right, {}, 1});
            rt.tick();
            rt.window().push(mayag::MouseUp{pc, mayag::MouseButton::right, {}});
            settle();
            const auto acts = hand::detail::menu_actions(m());
            ok(m().menu.open && m().menu.kind == hand::MenuModel::Kind::tab && !acts.empty(), "right-click a tab: its menu");
            rt.press_key(K::escape, {});
            settle();
            ok(!m().menu.open, "...esc closes it");
        }
        if (chip) {
            const Vec2 p0 = chip->center();
            const float top = hand::detail::area_top(m());
            const Vec2 drop{m().area.x * 0.92f, top + m().area.y * 0.5f};
            rt.window().push(mayag::MouseMove{p0, {}, {}});
            rt.window().push(mayag::MouseDown{p0, mayag::MouseButton::left, {}, 1});
            rt.tick();
            for (int i = 1; i <= 8; ++i) {
                const float k = static_cast<float>(i) / 8.0f;
                rt.window().push(mayag::MouseMove{p0 + (drop - p0) * k, {}, {}});
                rt.tick();
            }
            ok(m().strip.tear && m().tab().sid == b && m().strip.tear->dock && m().strip.tear->dock->side == hand::Dir::right,
               "dragged off the strip, the tab tears: the window shows the tab it would join, the drop side under the pointer");
            for (int i = 0; i < 20; ++i) rt.tick();
            ok(m().strip.dock_t > 0.95f, "...and a preview of the half it would take");
            rt.window().push(mayag::MouseUp{drop, mayag::MouseButton::left, {}});
            settle();
        }
        ok(m().tab_count() == tabs0 && m().split() && m().tab().sid == a && m().tab().layout.across &&
               m().tab().layout.kids.size() == 2 && m().tab().layout.kids[1].sid == a && !m().strip.tear,
           "...dropped, it docks on the right as a split, focused");

        // the mouse does the rest: a right-click menu, a pane's grip, arrange mode's buttons
        const auto box_of = [&](hand::SessionId s) -> std::optional<mayag::Rect> {
            for (const auto& pb : hand::detail::window_panes(m()).panes)
                if (pb.sid == s) return pb.r;
            return std::nullopt;
        };
        const auto click = [&](Vec2 p, mayag::MouseButton btn = mayag::MouseButton::left) {
            rt.window().push(mayag::MouseMove{p, {}, {}});
            rt.tick();
            rt.window().push(mayag::MouseDown{p, btn, {}, 1});
            rt.tick();
            rt.window().push(mayag::MouseUp{p, btn, {}});
            settle();
        };
        const auto index_of = [&](const std::vector<hand::detail::Action>& acts, std::string_view label) -> std::optional<std::size_t> {
            for (std::size_t i = 0; i < acts.size(); ++i) if (acts[i].label == label) return i;
            return std::nullopt;
        };
        if (const auto rb = box_of(b)) {
            click(rb->center(), mayag::MouseButton::right);
            ok(m().menu.open && m().menu.kind == hand::MenuModel::Kind::pane && m().tab().sid == b,
               "right-click a pane: its menu, and the pane takes the focus");
            const auto k = index_of(hand::detail::menu_actions(m()), "Split down");
            const auto item = k ? rt.node_rect(dsl::part_id("menu", *k)) : std::nullopt;
            ok(item.has_value() && !hand::detail::menu_actions(m())[*k].keys.empty(), "...every entry names its key (Split down: there)");
            if (item) click(item->center());
            ok(!m().menu.open && m().tab().panes.size() == 2, "...a click on an entry does it, and the menu closes");
        }
        {   // the new pane (below b), by its grip, onto the middle of a: they trade places
            const hand::SessionId c3 = m().tab().sid;
            const auto grip = rt.node_rect(hand::detail::grip_id(c3));
            const auto ra = box_of(a);
            ok(grip.has_value(), "a pane of a split has a grip at its top");
            if (grip && ra) {
                const Vec2 p0 = grip->center(), drop = ra->center();
                rt.window().push(mayag::MouseMove{p0, {}, {}});
                rt.tick();
                rt.window().push(mayag::MouseDown{p0, mayag::MouseButton::left, {}, 1});
                rt.tick();
                for (int i = 1; i <= 8; ++i) {
                    rt.window().push(mayag::MouseMove{p0 + (drop - p0) * (static_cast<float>(i) / 8.0f), {}, {}});
                    rt.tick();
                }
                ok(m().arrange.hold && m().arrange.hold->moving && m().arrange.hold->dock && m().arrange.hold->dock->swap,
                   "dragged by its grip, the pane follows the pointer; over another's middle: a swap");
                rt.window().push(mayag::MouseUp{drop, mayag::MouseButton::left, {}});
                settle();
                const auto now_c = box_of(c3), now_a = box_of(a);
                ok(!m().arrange.hold && now_c && now_a && std::fabs(now_c->center().x - ra->center().x) < 2.0f &&
                       std::fabs(now_c->center().y - ra->center().y) < 2.0f,
                   "...dropped: the two panes trade places");
            }
            rt.send(hand::App::Msg{hand::App::ClosePane{c3, hand::Confirm::given}});
            settle();
        }
        rt.press_key(K::a, cs);
        settle();
        {
            const std::size_t panes0 = m().tab().panes.size();
            const auto k = index_of(hand::detail::arrange_actions(m()), "Split right");
            const auto btn = k ? rt.node_rect(dsl::part_id("arrange", *k)) : std::nullopt;
            ok(m().arrange.open && btn.has_value(), "arrange mode shows a button for each action");
            if (btn) click(btn->center());
            ok(m().tab().panes.size() == panes0 + 1 && m().arrange.open, "...a click on one does it, and arrange mode stays");
            rt.press_key(K::x, {});
            settle();
            if (m().dialog.ask) rt.press_key(K::enter);
            settle();
        }
        rt.press_key(K::escape, {});
        settle();
        rt.send(hand::App::Msg{hand::App::FocusPane{a}});
        settle();
        rt.press_key(K::w, cs);   // back to one pane for the suites after
        settle();
        ok(!m().split() && m().tab().sid == b && m().tab_count() == tabs0, "(closed: one pane again)");
        rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[2J\x1b[H"}}});
        settle();
    }

    // ── selection.follow_output: off (the default), the view holds on a selection ──
    {
        std::string fill = "\x1b[2J\x1b[H";
        for (int i = 0; i < 80; ++i) fill += "line " + std::to_string(i) + "\r\n";
        rt.send(hand::App::Msg{hand::App::Output{fill}});
        settle();
        auto& t = *m().tab().term;
        constexpr int row = 3;
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) {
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
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) {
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

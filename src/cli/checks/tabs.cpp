// hand::cli::checks — tabs: open, switch, move, drag, close, background output.

#include "suites.hpp"

#include "../../app/detail.hpp"
#include "../../view/view.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

void tabs([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    // ── tabs ────────────────────────────────────────────────────────────
    using K = mayag::Key;
    rt.window().drive_frames(true);
    // the pill's motion is what these check; line (the default) has none
    rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) {
        mm.cfg.decorations = true; mm.cfg.tabs_always = false;   // the strip only from the second tab, like foot
        mm.strip.t = 0.0f; hand::App::fit(mm);
        mm.cfg.tab_style = hand::TabStyle::pill; mm.cfg.tab_height = 40.0f; }}});
    const auto settle = [&] { for (int i = 0; i < 60; ++i) rt.tick(); };
    settle();
    ok(rt.model().tab_count() == 1 && rt.model().strip_h() == 0.0f, "one tab: no strip, like foot");
    const int rows1 = rt.model().tab().term->rows();
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[2J\x1b[HTAB-ONE"}}});
    rt.press_key(K::t, Mods{.shift = true, .ctrl = true});
    settle();
    ok(rt.model().tab_count() == 2 && rt.model().active() == 1, "ctrl+shift+t opens a tab and switches to it");
    ok(rt.model().strip_h() > 30.0f && rt.node_rect(dsl::node_id("tabs")).has_value(), "the tab strip slides in");
    ok(rt.model().tab().term->rows() < rows1, "and every grid refits below it");
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\x1b[2J\x1b[HTAB-TWO"}}});
    const auto top = [&] {   // the whole visible screen, as one string
        std::string s0;
        const auto g = rt.model().tab().term->snapshot();
        for (const auto& l : g.lines) for (const auto& c : l.cells) s0 += c.text;
        return s0;
    };
    const auto has = [&](const char* w) { return top().find(w) != std::string::npos; };
    ok(has("TAB-TWO") && !has("TAB-ONE"), "the new tab has its own screen");
    rt.press_key(K::tab, Mods{.ctrl = true});
    settle();
    ok(rt.model().active() == 0 && has("TAB-ONE") && !has("TAB-TWO"), "ctrl+tab switches back, screen intact");
    // output for a background tab lands there, and marks it
    const hand::SessionId bg = rt.model().tabs[1].sid;
    rt.send(hand::App::Msg{hand::App::Output{std::string{"\r\nbackground!"}, bg}});
    rt.tick();
    ok(rt.model().tabs[1].unread && !has("background!"), "background output goes to its tab and marks it unread");
    rt.press_key(K::n2, Mods{.alt = true});
    settle();
    ok(rt.model().active() == 1 && !rt.model().tab().unread, "alt+2 jumps to it, and it is read");
    rt.press_key(K::t, Mods{.shift = true, .ctrl = true});
    settle();
    rt.press_key(K::page_up, Mods{.shift = true, .ctrl = true});
    settle();
    ok(rt.model().tab_count() == 3 && rt.model().active() == 1, "ctrl+shift+pgup moves the tab left");
    rt.click(dsl::part_id("tabs", 0));
    settle();
    ok(rt.model().active() == 0, "clicking a tab selects it");
    ok(rt.model().strip.motion.pill.ready(), "the active pill tracks it");
    {   // the marker: aligned with its tab, and elastic on the way
        using E6 = mayag::Edit<hand::App::Model>;
        rt.send(hand::App::Msg{E6{[](hand::App::Model& m) { m.cfg.tab_style = hand::TabStyle::underline; m.cfg.tab_anim = hand::TabAnim::stretch; }}});
        settle();
        const auto tab0 = rt.node_rect(dsl::part_id("tabs", 0)), mk = rt.node_rect(dsl::node_id("tabs.marker"));
        const auto strip = rt.node_rect(dsl::node_id("tabs"));
        const bool aligned = tab0 && mk && strip && mk->left() >= tab0->left() - 0.5f && mk->right() <= tab0->right() + 0.5f &&
                             std::fabs((mk->left() - tab0->left()) - (tab0->right() - mk->right())) < 1.0f &&
                             std::fabs(mk->bottom() - strip->bottom()) < 1.0f;
        ok(aligned, "the underline is centred on its tab, on the strip's edge");
        rt.click(dsl::part_id("tabs", 2));
        rt.tick(); rt.tick();
        const auto mid = rt.node_rect(dsl::node_id("tabs.marker"));
        const auto tab2 = rt.node_rect(dsl::part_id("tabs", 2));
        settle();
        const auto end = rt.node_rect(dsl::node_id("tabs.marker"));
        ok(mid && end && mid->width() > end->width() + 1.0f, "on the way to the next tab it stretches");
        ok(end && tab2 && std::fabs(end->center().x - tab2->center().x) < 1.0f && end->width() <= tab2->width() && end->width() >= tab2->width() - 20.5f,
           "...and lands centred on it, its own width again (a little in from its sides)");
        rt.click(dsl::part_id("tabs", 0));
        settle();
    }
    {
        // ── hover a tab, then its ×: it appears and stays, frame after frame ──
        using E9 = mayag::Edit<hand::App::Model>;
        int flicker = 0;
        std::string which;
        for (int style = 0; style < 12; ++style) {
            rt.send(hand::App::Msg{E9{[style](hand::App::Model& mm) {
                mm.cfg.tab_style = static_cast<hand::TabStyle>(style);
                mm.cfg.tab_height = dsl::tab_style_mono(mm.cfg.tab_style) ? 26.0f : 36.0f;
                hand::App::fit(mm); }}});
            settle();
            for (std::size_t t = 0; t < 2; ++t) {
                // a real pointer: across the whole tab, a few px at a time
                const auto tr = rt.node_rect(dsl::part_id("tabs", t));
                if (tr) {
                    int lost = 0, moved = 0;
                    for (float x = tr->left() + 2.0f; x < tr->right() - 1.0f; x += 2.0f) {
                        rt.window().move_to(Vec2{x, tr->center().y});
                        rt.tick();
                        if (!rt.node_rect(dsl::part_id("tabs", dsl::tab_part_close + t))) ++lost;
                        const auto now = rt.node_rect(dsl::part_id("tabs", t));
                        if (!now || std::fabs(now->width() - tr->width()) > 0.5f || std::fabs(now->left() - tr->left()) > 0.5f) ++moved;
                    }
                    if (lost) { ++flicker; which += " s" + std::to_string(style) + "t" + std::to_string(t) + ":sweep-lost" + std::to_string(lost); }
                    if (moved) { ++flicker; which += " s" + std::to_string(style) + "t" + std::to_string(t) + ":reflowed" + std::to_string(moved); }
                }
                rt.window().move_to(rt.host().center_of(dsl::part_id("tabs", t)));
                for (int f = 0; f < 4; ++f) rt.tick();
                const auto x = rt.node_rect(dsl::part_id("tabs", dsl::tab_part_close + t));
                if (!x) { ++flicker; which += " s" + std::to_string(style) + "t" + std::to_string(t) + ":no-x"; continue; }
                rt.window().move_to(x->center());
                for (int f = 0; f < 12; ++f) {
                    rt.tick();
                    const auto x2 = rt.node_rect(dsl::part_id("tabs", dsl::tab_part_close + t));
                    if (!x2 || std::fabs(x2->center().x - x->center().x) > 0.5f) {
                        ++flicker; which += " s" + std::to_string(style) + "t" + std::to_string(t) + "@" + std::to_string(f);
                        break;
                    }
                }
            }
        }
        if (flicker) std::printf("    close button unsteady:%s\n", which.c_str());
        ok(flicker == 0, "every tab style: the \u00D7 shows on hover and holds still under the pointer");
        rt.window().move_to(Vec2{-50.0f, -50.0f});
        rt.send(hand::App::Msg{E9{[](hand::App::Model& mm) { mm.cfg.tab_style = hand::TabStyle::pill; mm.cfg.tab_height = 40.0f; hand::App::fit(mm); }}});
        settle();
    }
    {
        // ── responsive: six tabs, every style, wide to narrow ──────────
        using A = hand::App;
        using E7 = mayag::Edit<hand::App::Model>;
        const std::size_t was = rt.model().active(), had = rt.model().tab_count();
        const Vec2 win0 = rt.model().win;
        std::vector<hand::SessionId> before;
        std::vector<std::string> procs0;
        for (std::size_t i = 0; i < had; ++i) { before.push_back(rt.model().at(i).sid); procs0.push_back(rt.model().at(i).proc); }
        while (rt.model().tab_count() < 6) rt.send(A::Msg{A::NewTab{}});
        settle();
        rt.send(A::Msg{E7{[](A::Model& mm) {
            static const char* procs[] = {"nvim", "cargo", "zsh", "htop", "less", "python3"};
            for (std::size_t i = 0; i < mm.tab_count(); ++i) mm.at(i).proc = procs[i % 6];
            mm.cfg.tab_title = hand::TabTitle::folder_program; }}});
        std::string bad;
        for (int style = 0; style < 12; ++style) {
            for (const float w : {1400.0f, 640.0f, 400.0f}) {
                rt.window().resize(Vec2{w, size.y});
                rt.send(A::Msg{E7{[style](A::Model& mm) {
                    mm.cfg.tab_style = static_cast<hand::TabStyle>(style);
                    mm.cfg.tab_height = dsl::tab_style_mono(mm.cfg.tab_style) ? 26.0f : 36.0f;
                    A::fit(mm); }}});
                settle();
                const auto strip = rt.node_rect(dsl::node_id("tabs"));
                const auto plus = rt.node_rect(dsl::part_id("tabs", dsl::part_inc));
                std::optional<mayag::Rect> prev;
                const std::string at = " s" + std::to_string(style) + "@" + std::to_string(static_cast<int>(w));
                if (!strip || !plus || plus->right() > strip->right() + 0.5f) { bad += at + ":+"; continue; }
                for (std::size_t i = 0; i < rt.model().tab_count(); ++i) {
                    const auto r = rt.node_rect(dsl::part_id("tabs", i));
                    if (!r || r->left() < strip->left() - 0.5f || r->right() > strip->right() + 0.5f) { bad += at + ":off" + std::to_string(i); break; }
                    if (prev && r->left() < prev->right() - 0.5f) { bad += at + ":over" + std::to_string(i); break; }
                    prev = r;
                }
                if (prev && prev->right() > plus->left() + 0.5f) bad += at + ":under+";
            }
        }
        if (!bad.empty()) std::printf("    strip:%s\n", bad.c_str());
        ok(bad.empty(), "every tab style, six tabs, 1400 to 400 px wide: every tab and the + on the strip, side by side");
        rt.window().resize(win0);
        // the marker of each new style on its tab
        std::string off;
        for (const auto st : {hand::TabStyle::browser, hand::TabStyle::segment, hand::TabStyle::minimal, hand::TabStyle::slant,
                              hand::TabStyle::capsule, hand::TabStyle::neon, hand::TabStyle::pill}) {
            rt.send(A::Msg{E7{[st](A::Model& mm) { mm.cfg.tab_style = st; mm.cfg.tab_height = 36.0f; mm.cfg.tab_anim = hand::TabAnim::slide; A::fit(mm); }}});
            rt.click(dsl::part_id("tabs", 2));
            settle();
            const auto tab = rt.node_rect(dsl::part_id("tabs", 2)), mk = rt.node_rect(dsl::node_id("tabs.marker"));
            const bool inset = st == hand::TabStyle::minimal || st == hand::TabStyle::neon;   // a bar under the words, not the tab's width
            const bool good = tab && mk && std::fabs(mk->center().x - tab->center().x) < 1.0f &&
                              (inset ? mk->width() < tab->width() : std::fabs(mk->width() - tab->width()) < 1.0f) &&
                              (st != hand::TabStyle::segment || std::fabs(mk->top() - tab->top()) < 1.0f);
            if (!good) {
                off += " " + std::to_string(static_cast<int>(st));
                if (tab && mk) std::printf("    marker %d: tab %.1f,%.1f %.1fx%.1f  marker %.1f,%.1f %.1fx%.1f\n", static_cast<int>(st), tab->left(), tab->top(),
                                           tab->width(), tab->height(), mk->left(), mk->top(), mk->width(), mk->height());
            }
        }
        ok(off.empty(), "browser, segment, minimal, slant, capsule, neon, pill: the marker lands on its tab" + (off.empty() ? std::string{} : " (off:" + off + ")"));
        {   // a window edge dragged: on every frame of it the marker is ON its tab, not a frame behind
            const Vec2 w0 = rt.window().size();
            std::string drift;
            for (const auto st : {hand::TabStyle::pill, hand::TabStyle::underline, hand::TabStyle::browser, hand::TabStyle::slant, hand::TabStyle::capsule}) {
                rt.send(A::Msg{E7{[st](A::Model& mm) { mm.cfg.tab_style = st; mm.cfg.tab_height = 36.0f; A::fit(mm); }}});
                settle();
                int frame = 0;
                for (const float k : {0.95f, 0.9f, 0.82f, 0.74f, 0.66f, 0.74f, 0.86f, 1.0f}) {
                    rt.window().resize(Vec2{std::round(w0.x * k), w0.y});
                    rt.tick();
                    ++frame;
                    const auto tab = rt.node_rect(dsl::part_id("tabs", 2)), mk = rt.node_rect(dsl::node_id("tabs.marker"));
                    if (!tab || !mk || std::fabs(mk->center().x - tab->center().x) > 1.0f) {
                        drift += " " + std::to_string(static_cast<int>(st));
                        if (tab && mk) std::printf("    drag, style %d, frame %d: tab centre %.1f, marker centre %.1f\n", static_cast<int>(st), frame,
                                                   tab->center().x, mk->center().x);
                        break;
                    }
                }
            }
            rt.window().resize(w0);
            settle();
            ok(drift.empty(), "a window edge dragged: the active tab's marker stays on its tab, every frame" + (drift.empty() ? std::string{} : " (off:" + drift + ")"));
        }
        // the folder, then the program in it; an idle shell: the folder alone
        rt.send(A::Msg{A::Output{std::string{"\x1b]7;file:///tmp/fp-check\a"}}});
        rt.tick();
        dsl::TermTabInfo prog, idle;
        rt.send(A::Msg{E7{[&](A::Model& mm) {
            mm.tab().proc = "nvim"; prog = hand::view::tab_info(mm, mm.active());
            mm.tab().proc = "zsh";  idle = hand::view::tab_info(mm, mm.active()); }}});
        ok(prog.title == "fp-check" && prog.detail == "nvim" && idle.title == "fp-check" && idle.detail.empty(),
           "tabs.title folder_program: the folder, then the program in it (an idle shell: the folder alone)");
        {   // a program started with a long line, that then draws over the line: the tab still says its name alone
            rt.send(A::Msg{A::Output{std::string{"\x1b[2J\x1b[H\x1b]133;A\a$ \x1b]133;B\aNO_COLOR=1 /usr/bin/xibe --resume last\r\n\x1b]133;C\a"}}});
            rt.tick();
            rt.send(A::Msg{A::Output{std::string{"\x1b[2J\x1b[H\xe2\x96\x88 306 \xc2\xb7 // pull the latest\r\nloaded: project\r\n"}}});
            rt.tick();
            dsl::TermTabInfo seen, unseen;
            std::string line;
            rt.send(A::Msg{E7{[&](A::Model& mm) {
                const auto cs = mm.tab().term->commands();
                line = cs.empty() ? std::string{} : mm.tab().term->command_text(cs.back());
                mm.tab().proc = "xibe"; seen = hand::view::tab_info(mm, mm.active());
                mm.tab().proc = "zsh";  unseen = hand::view::tab_info(mm, mm.active()); }}});
            ok(line == "NO_COLOR=1 /usr/bin/xibe --resume last" && seen.detail == "xibe" && unseen.detail == "xibe",
               "...by its name alone, whatever line started it and whatever it drew over that line (" + seen.detail + " | " + unseen.detail + " | " + line + ")");
            rt.send(A::Msg{A::Output{std::string{"\x1b]133;D;0\a\x1b[2J\x1b[H"}}});
            rt.tick();
        }
        {
            const auto& pal = rt.model().palette;
            bool scheme = prog.hue != 0;
            bool found = false;
            for (const int s : {2, 3, 4, 5, 6}) found = found || (pal.ansi[s] & 0xFFFFFFu) == prog.hue;
            ok(scheme && found, "a tab's colour is one of the scheme's own (its blue, magenta, cyan, green or yellow)");
        }
        {   // the window's close button lights in each scheme's red, its \u00d7 in an ink that reads on it
            std::string worst;
            for (std::size_t s = 0; s < hand::preset_count(); ++s) {
                const hand::Palette pal = hand::preset_palette(s);
                mayag::Theme th0;
                th0.background = dsl::rgb_hex(pal.bg & 0xFFFFFFu);
                const auto red = dsl::rgb_hex(pal.ansi[1] & 0xFFFFFFu);
                if (mayag::contrast_ratio(dsl::ink_on_danger(th0, red), red) < 4.5f)
                    worst += (worst.empty() ? "" : ", ") + std::string{hand::preset_name(s)};
            }
            if (!worst.empty()) std::printf("    under 4.5:1: %s\n", worst.c_str());
            ok(worst.empty(), "the window's close lights in every scheme's own red, its \u00d7 legible on it");
        }
        ok(dsl::cut_cells("hand", 3) == "ha\u2026" && dsl::cut_cells("\u65E5\u672C\u8A9E\u30D5\u30A9", 5) == "\u65E5\u672C\u2026" &&
               dsl::cut_cells("notes", 9) == "notes",
           "a mono tab's words cut by cells, between graphemes (wide ones count two)");
        // the tabs this opened go again, by identity (a new tab opens beside the active one)
        for (std::size_t i = rt.model().tab_count(); i-- > 0;)
            if (std::ranges::find(before, rt.model().at(i).sid) == before.end())
                rt.send(A::Msg{A::CloseTab{hand::TabIndex{i}, hand::Confirm::given}});
        settle();
        if (const auto k = rt.model().tab_of(before[std::min(was, before.size() - 1)])) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*k}}});
        rt.send(A::Msg{E7{[&](A::Model& mm) {   // the programs this made up go too: a busy tab asks before it closes
            for (std::size_t k = 0; k < before.size(); ++k)
                if (hand::Session* s = mm.session(before[k])) s->proc = procs0[k];
            mm.cfg.tab_style = hand::TabStyle::pill; mm.cfg.tab_height = 40.0f; A::fit(mm); }}});
        settle();
        if (rt.model().tab_count() != had) std::printf("    tabs left: %zu (had %zu)\n", rt.model().tab_count(), had);
    }
    {   // ctrl+tab is the window's even on the settings tab (its panel took it as "next section")
        using A = hand::App;
        const hand::SessionId back = rt.model().tab().sid;
        rt.press_key(K::comma, Mods{.ctrl = true});
        settle();
        const bool on_settings = rt.model().tab().settings;
        const std::size_t at = rt.model().active();
        rt.press_key(K::tab, Mods{.ctrl = true});
        settle();
        ok(on_settings && rt.model().active() != at && !rt.model().tab().settings,
           "ctrl+tab on the settings tab steps to the next tab, not the settings' next section");
        for (std::size_t i = rt.model().tab_count(); i-- > 0;)
            if (rt.model().at(i).settings) rt.send(A::Msg{A::CloseTab{hand::TabIndex{i}, hand::Confirm::given}});
        settle();
        if (const auto k = rt.model().tab_of(back)) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*k}}});
        settle();
    }
    rt.press_key(K::w, Mods{.shift = true, .ctrl = true});
    settle();
    ok(rt.model().tab_count() == 2, "ctrl+shift+w closes the tab");
    {   // "close tab 2?" is up, and the tab closes by itself (its shell exits): the
        // next frame drew the question about a freed tab -- the SIGSEGV in busy_of
        using A = hand::App;
        using E9 = mayag::Edit<hand::App::Model>;
        rt.send(A::Msg{E9{[](A::Model& mm) { mm.cfg.close_confirm = hand::CloseConfirm::always; }}});
        rt.send(A::Msg{A::CloseTab{hand::TabIndex{1}}});
        const bool asked = rt.model().dialog.ask.has_value();
        rt.send(A::Msg{A::CloseTab{hand::TabIndex{1}, hand::Confirm::given}});   // gone, as an exit would
        settle();
        ok(asked && !rt.model().dialog.ask && rt.model().tab_count() == 1,
           "a tab that closes while 'close it?' is asked takes the question with it (it was a crash)");
        // asked about one tab, then the tabs move: the answer closes THAT tab
        rt.send(A::Msg{A::NewTab{}});
        rt.send(A::Msg{A::NewTab{}});
        settle();
        {   // where a new tab opens (tabs.new_tab): next to the current one, or at the end
            const hand::SessionId a = rt.model().at(0).sid, b = rt.model().at(1).sid;
            rt.send(A::Msg{A::SelectTab{hand::TabIndex{0}}});
            rt.send(A::Msg{A::NewTab{}});
            settle();
            const bool next = rt.model().active() == 1 && rt.model().at(0).sid == a && rt.model().at(2).sid == b;
            rt.send(A::Msg{A::CloseTab{hand::TabIndex{1}, hand::Confirm::given}});
            rt.send(A::Msg{A::SelectTab{hand::TabIndex{0}}});
            rt.send(A::Msg{E9{[](A::Model& mm) { mm.cfg.tabs_new_end = true; }}});
            rt.send(A::Msg{A::NewTab{}});
            settle();
            const bool end = rt.model().tab_count() == 4 && rt.model().active() == 3 && rt.model().at(1).sid == b;
            rt.send(A::Msg{A::CloseTab{hand::TabIndex{3}, hand::Confirm::given}});
            rt.send(A::Msg{E9{[](A::Model& mm) { mm.cfg.tabs_new_end = false; }}});
            settle();
            ok(next && end && rt.model().tab_count() == 3, "a new tab opens right after the current one (tabs.new_tab end: at the end of the strip)");
        }
        const hand::SessionId first = rt.model().at(0).sid, last = rt.model().at(2).sid;
        rt.send(A::Msg{A::SelectTab{hand::TabIndex{2}}});
        rt.send(A::Msg{A::CloseTab{hand::TabIndex{2}}});
        rt.send(A::Msg{A::MoveTab{hand::Step::backward}});
        rt.send(A::Msg{A::MoveTab{hand::Step::backward}});
        settle();
        rt.send(A::Msg{A::Answer{A::Answer::Choose{1}}});
        settle();
        ok(rt.model().tab_count() == 2 && !rt.model().tabs.find(last) && rt.model().tabs.find(first),
           "...and one moved while asked is the one that closes");
        rt.send(A::Msg{E9{[](A::Model& mm) { mm.cfg.close_confirm = hand::CloseConfirm::running; }}});
    }
    rt.send(hand::App::Msg{hand::App::CloseTab{hand::TabIndex{1}}});
    settle();
    ok(rt.model().tab_count() == 1 && rt.model().strip_h() == 0.0f && rt.model().tab().term->rows() == rows1,
       "back to one tab: the strip slides away and the grid gets its rows back");
    {
        // ── no system title bar (the default): the strip IS the title area ──
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) {
            mm.cfg = hand::reference_config(); mm.cfg.demo = true; hand::App::fit(mm); }}});
        settle();
        ok(rt.model().tab_count() == 1 && rt.model().strip_h() > 20.0f &&
           rt.node_rect(dsl::part_id("tabs", dsl::tab_part_window + 2)).has_value(),
           "undecorated: one tab still has the strip, with \u2212 \u25A1 \u00D7 on its right");
        const auto close = rt.node_rect(dsl::part_id("tabs", dsl::tab_part_window + 2));
        const auto strip = rt.node_rect(dsl::node_id("tabs"));
        ok(close && strip && std::fabs(close->right() - strip->right()) < 1.0f && std::fabs(close->top() - strip->top()) < 1.0f,
           "...flush in the top-right corner");
        const int moves0 = rt.window().moves();
        const Vec2 empty{strip->right() - 300.0f, strip->center().y};
        rt.window().push(mayag::MouseMove{empty, {}, {}});
        rt.window().push(mayag::MouseDown{empty, mayag::MouseButton::left, {}, 1});
        rt.tick();
        rt.window().push(mayag::MouseUp{empty, mayag::MouseButton::left, {}});
        rt.tick();
        ok(rt.window().moves() == moves0 + 1, "pressing the strip's empty space moves the window");
        rt.click(dsl::part_id("tabs", dsl::tab_part_window + 1));
        ok(rt.window().maximized(), "\u25A1 maximises");
        rt.click(dsl::part_id("tabs", dsl::tab_part_window + 1));
        const int mins = rt.window().minimizes();
        rt.click(dsl::part_id("tabs", dsl::tab_part_window + 0));
        ok(!rt.window().maximized() && rt.window().minimizes() == mins + 1, "...and back; \u2212 minimises");
        // tabs.always off: no strip with one tab; the top edge brings the title area
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) { mm.cfg.tabs_always = false; }}});
        settle();
        ok(rt.model().strip_h() == 0.0f && !rt.node_rect(dsl::node_id("tabs")).has_value(), "tabs.always off: one tab, no strip");
        const auto c0 = rt.node_rect(dsl::part_id("corner", dsl::tab_part_window + 0));
        const auto cx = rt.node_rect(dsl::part_id("corner", dsl::tab_part_window + 2));
        ok(c0 && cx && c0->left() < 1.0f && c0->top() < 1.0f && cx->height() < 24.0f && cx->left() > c0->left(),
           "...the window's buttons sit small in the top-left corner, \u2212 \u25A1 \u00D7 in order");
        ok(c0 && hand::detail::in_corner(rt.model(), mayag::Vec2{c0->left() + 2.0f, 4.0f})
               && !hand::detail::in_corner(rt.model(), mayag::Vec2{rt.model().win.x - 20.0f, 4.0f}),
           "...and a press there is theirs, one at the top right is the terminal's");
        ok(hand::detail::term_top(rt.model()) == 0.0f && rt.model().size.y == rt.model().win.y,
           "...and take no room: the terminal has the whole window, they lie over it");
        if (c0) {
            const auto brightest = [&](Vec2 pointer) {
                rt.window().move_to(pointer);
                for (int i = 0; i < 4; ++i) rt.tick();
                const auto px = rt.window().read_pixels();
                const float s = rt.window().dpi_scale();
                const auto W = static_cast<std::size_t>(rt.window().size().x * s);
                int most = 0;
                for (auto y = static_cast<std::size_t>(c0->top() * s); y < static_cast<std::size_t>(c0->bottom() * s); ++y)
                    for (auto x = static_cast<std::size_t>(c0->left() * s); x < static_cast<std::size_t>(c0->right() * s); ++x) {
                        const std::size_t i = (y * W + x) * 4;
                        most = std::max(most, px[i] + px[i + 1] + px[i + 2]);
                    }
                return most;
            };
            rt.send(hand::App::Msg{hand::App::Output{"\x1b[2J\x1b[H\x1b[5;1H"}});   // nothing under them
            const int rest = brightest(Vec2{rt.model().win.x * 0.5f, rt.model().win.y * 0.5f}), lit = brightest(c0->center());
            ok(rest < lit * 3 / 4, ("...faint until the pointer is on them (" + std::to_string(rest) + ", then " + std::to_string(lit) + " of 765)").c_str());
        }
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm2) { mm2.minimap.width = 96.0f; }}});
        rt.tick();
        const auto cx2 = rt.node_rect(dsl::part_id("corner", dsl::tab_part_window + 2));
        ok(cx2 && std::fabs(cx2->left() - cx->left()) < 0.5f, "...and stay put as the scrollbar widens");
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm2) { mm2.minimap.width = 14.0f; }}});
        rt.tick();
        const int mins2 = rt.window().minimizes();
        rt.click(dsl::part_id("corner", dsl::tab_part_window + 0));
        ok(rt.window().minimizes() == mins2 + 1, "...and work");
        {   // a drag that starts on a button is the title area's: it moves the window, and presses nothing
            const auto mx = rt.node_rect(dsl::part_id("corner", dsl::tab_part_window + 1));
            const int moves1 = rt.window().moves();
            const bool max0 = rt.window().maximized();
            const Vec2 a = mx ? mx->center() : Vec2{};
            rt.window().push(mayag::MouseMove{a, {}, {}});
            rt.window().push(mayag::MouseDown{a, mayag::MouseButton::left, {}, 1});
            rt.tick();
            rt.window().push(mayag::MouseMove{a + Vec2{12.0f, 6.0f}, {}, {}});
            rt.tick();
            rt.window().push(mayag::MouseMove{a + Vec2{24.0f, 9.0f}, {}, {}});
            rt.tick();
            rt.window().push(mayag::MouseUp{a + Vec2{24.0f, 9.0f}, mayag::MouseButton::left, {}});
            rt.tick();
            ok(mx && rt.window().moves() == moves1 + 1 && rt.window().maximized() == max0,
               "...and dragging one moves the window, once, without pressing it");
            const auto tx = rt.node_rect(dsl::part_id("corner", dsl::tab_part_window + 2));
            const int moves2 = rt.window().moves();
            if (tx) {
                rt.window().push(mayag::MouseMove{tx->center(), {}, {}});
                rt.window().push(mayag::MouseDown{tx->center(), mayag::MouseButton::left, {}, 1});
                rt.tick();
                rt.window().push(mayag::MouseMove{tx->center() + Vec2{1.0f, 1.0f}, {}, {}});
                rt.tick();
                rt.window().push(mayag::MouseMove{tx->center(), {}, {}});   // a jitter under the threshold moves nothing
                rt.tick();
                rt.window().push(mayag::MouseMove{a, {}, {}});              // then away: a drag
                rt.tick();
                rt.window().push(mayag::MouseUp{a, mayag::MouseButton::left, {}});
                rt.tick();
            }
            ok(tx && rt.window().moves() == moves2 + 1, "...even from \u00D7, without closing anything");
        }
        rt.send(hand::App::Msg{mayag::Edit<hand::App::Model>{[](hand::App::Model& mm) { mm.cfg.tabs_always = true; }}});
        settle();
    }
    rt.window().drive_frames(false);
}

}  // namespace hand::cli::checks

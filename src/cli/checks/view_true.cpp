// hand::cli::checks — what is drawn over the cells stays on what it is about:
// selections and search matches as the scrollback turns over, links that wrap,
// pictures in every pane, the input method at the cursor.

#include "suites.hpp"
#include "../../app/detail.hpp"

#include <hand/core/text.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

void view_true(Runtime& rt, Vec2 size, Check& ok) {
    const Palette pal = palette_of(reference_config());
    const auto lines = [](int from, int to) {
        std::string s;
        for (int i = from; i < to; ++i) s += "line " + std::to_string(i) + "\r\n";
        return s;
    };
    // ── a scrollback at its cap drops its oldest line for each new one ──
    {
        Term t{40, 10, pal, 50};
        (void)t.feed(lines(0, 200) + "NEEDLE here\r\n" + lines(200, 205));
        ok(t.search("NEEDLE") == 1, "a search finds its line in a full scrollback");
        const auto row = t.search_rows().front();
        t.select_abs(row, 0, row, 5, 0);
        ok(t.selection_text() == "NEEDLE", "...and it can be selected");
        (void)t.feed(lines(205, 225));
        ok(t.selection_text() == "NEEDLE", "a selection stays on its text as a full scrollback turns over (it reads '" + t.selection_text() + "')");
        const auto at = t.search_rows();
        std::string found;
        if (!at.empty()) for (const char32_t c : t.line(at.front()).substr(0, 6)) found += static_cast<char>(c);
        ok(found == "NEEDLE", "...and so does a search match (it marks '" + found + "')");
        (void)t.feed(lines(225, 400));
        ok(!t.has_selection() || t.selection_text().empty(), "a selection whose text left the scrollback is gone");
        ok(t.search_count() == 0, "...and so is a match");
    }
    {   // shell marks count rows the same way
        Term t{40, 10, pal, 50};
        (void)t.feed(lines(0, 60) + "\x1b]133;A\a$ \x1b]133;B\amake\r\n\x1b]133;C\abuilding\r\n\x1b]133;D;0\a");
        (void)t.feed(lines(60, 90));
        std::string typed, printed;
        if (!t.commands().empty()) { typed = t.command_text(t.commands().back()); printed = t.output_text(t.commands().back()); }
        ok(typed == "make" && printed.starts_with("building"), "a command is still its own line and output as a full scrollback turns over ('" + typed + "', '" + printed + "')");
    }
    {   // the scrollback setting raised while a full-screen program is up
        Term t{40, 10, pal, 20};
        (void)t.feed(lines(0, 100) + "\x1b[?1049h");
        t.set_scrollback(200);
        (void)t.feed("\x1b[?1049l" + lines(100, 180));
        int n = -1, gaps = 0;
        for (std::int64_t r = 0; r + 1 < t.total_rows(); ++r) {
            std::string s;
            for (const char32_t c : t.line(r)) if (c >= U'0' && c <= U'9') s += static_cast<char>(c);
            const int at = s.empty() ? -1 : std::stoi(s);
            gaps += n >= 0 && at != n + 1 ? 1 : 0;
            n = at;
        }
        ok(gaps == 0 && n == 179 && t.total_rows() > 100, "a scrollback raised under a full-screen program keeps every line after it (" +
                                                             std::to_string(t.total_rows()) + " rows, " + std::to_string(gaps) + " gaps)");
    }
    {   // a kept tab opened again with vim up, in a window with a shorter scrollback
        Term a{40, 10, pal, 500}, b{40, 10, pal, 30};
        (void)a.feed(lines(0, 60) + "\x1b]133;A\a$ \x1b]133;B\amake\r\n\x1b]133;C\abuilding\r\n\x1b]133;D;0\a\x1b[?1049hvim");
        const bool took = b.unpack(a.pack());
        (void)b.feed("\x1b[?1049l");
        const auto& cs = b.commands();
        const std::string out = cs.empty() ? std::string{} : b.output_text(cs.back());
        ok(took && out.starts_with("building"), "a command's marks are on its lines in a tab taken over under a full-screen program ('" + out + "')");
    }
    {   // every width, there and back: what is selected is the same text
        Term t{40, 10, pal, 500};
        (void)t.feed(std::string(95, 'a') + " MARKED \xe4\xb8\xad\xe6\x96\x87 END " + std::string(50, 'b') + "\r\n" + lines(0, 6));
        t.select_abs(2, 16, 2, 30, 0);
        const std::string was = t.selection_text();
        std::string bad;
        for (const int cols : {39, 33, 20, 17, 9, 61, 120, 40}) {
            t.resize(cols, 10);
            if (t.selection_text() != was) bad += " " + std::to_string(cols) + ":'" + t.selection_text() + "'";
        }
        ok(was.starts_with("MARKED") && bad.empty(), "a selection is the same text at every width ('" + was + "'" + bad + ")");
    }
    ok(cut_text("\xe4\xb8\xad\xe6\x96\x87\xe4\xb8\xad", 6) == "\xe4\xb8\xad\xe2\x80\xa6" && cut_text("abc", 3) == "abc", "a label is cut between characters");
    {   // the window made narrower: every row is cut anew
        Term t{40, 10, pal, 500};
        (void)t.feed(std::string(70, 'a') + "\r\n" + std::string(70, 'b') + "\r\nNEEDLE here\r\n" + lines(0, 12));
        (void)t.search("NEEDLE");
        t.resize(20, 10);
        const auto at = t.search_rows();
        std::string found;
        if (!at.empty()) for (const char32_t c : t.line(at.front()).substr(0, 6)) found += static_cast<char>(c);
        ok(found == "NEEDLE", "a search match is on its text after a resize (it marks '" + found + "')");
    }
    {   // output that came while the search was open
        Term t{40, 10, pal, 500};
        (void)t.feed("one needle\r\n");
        (void)t.search("needle");
        (void)t.feed("two needle\r\n");
        ok(t.search_count() == 2, "output printed while a search is open is searched too (" + std::to_string(t.search_count()) + " of 2)");
        (void)t.feed("\x1b[2J\x1b[H");
        (void)t.feed("\x1b[3J");
        ok(t.search_count() == 0, "...and a match that was erased is not marked");
    }
    {
        Term t{40, 10, pal, 500};
        (void)t.feed("x \xe4\xb8\xad\xe6\x96\x87 y\r\n");
        ok(t.search("\xe4\xb8\xad\xe6\x96\x87") == 1, "a search finds wide characters side by side");
        const auto g = t.snapshot();
        ok(g.matches.size() == 1 && g.matches[0].col == 2 && g.matches[0].len == 4, "...and marks the cells they take");
    }
    {   // a common letter in a long history: what a frame costs
        Term t{80, 40, pal, 10000};
        std::string s;
        for (int i = 0; i < 10000; ++i) s += std::string(79, 'e') + "\r\n";
        (void)t.feed(s);
        const std::size_t n = t.search("e");
        const auto t0 = std::chrono::steady_clock::now();
        const auto g = t.snapshot();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        char what[128];
        std::snprintf(what, sizeof what, "a frame under a search with %zu matches is drawn in time (%.1f ms)", n, ms);
        ok(ms < 30.0 && !g.matches.empty(), what);
    }
    // ── links ──
    {
        Term t{30, 10, pal, 100};
        const std::string url = "https://example.com/a/long/path/that/wraps?q=1";
        (void)t.feed("see " + url + " ok\r\n");
        ok(t.link_at(10, 0) == url, "a link that wraps opens whole from its first row ('" + t.link_at(10, 0) + "')");
        ok(t.link_at(3, 1) == url, "...and from its second ('" + t.link_at(3, 1) + "')");
        const auto hints = t.hints();
        ok(std::ranges::any_of(hints, [&](const Term::Hint& h) { return h.text == url; }), "...and its hint is the whole of it");
        (void)t.feed("\x1b[2J\x1b[Hhttps://example.com/exactly30c\r\nnext\r\n");
        ok(t.link_at(3, 0) == "https://example.com/exactly30c", "a link that ends at the edge does not take the next line");
    }
    // ── a folder a shell names badly ──
    {
        bool threw = false;
        std::string cwd;
        Term t{40, 10, pal, 100};
        (void)t.feed("\x1b]7;file://box/tmp/100%zz/%4\x1b\\");
        try { cwd = t.cwd(); } catch (const std::exception&) { threw = true; }
        ok(!threw && cwd == "/tmp/100%zz/%4", "a folder with a bare % in it is read as it stands ('" + cwd + "')");
    }
    ok(hand::detail::short_path(rt.model(), rt.model().env.home + "2/x") == rt.model().env.home + "2/x",
       "a folder beside $HOME that starts with its name is not ~");

    // ── in the window ──
    const auto feed = [&](std::string s) { rt.send(App::Msg{App::Output{std::move(s)}}); rt.tick(); };
    const auto settle = [&] { for (int i = 0; i < 60; ++i) rt.tick(); };
    rt.window().drive_frames(true);
    rt.window().resize(size);
    feed("\x1b" "c");
    settle();
    {   // copy mode's cursor stays on its line as output goes on under it
        feed(lines(0, static_cast<int>(rt.model().cfg.scrollback) + 100));
        settle();
        rt.press_key(Key::m, Mods{.shift = true, .ctrl = true});
        for (int i = 0; i < 3; ++i) rt.press_key(Key::up, Mods{});
        const auto at = [&] { const auto& s = rt.model().tab(); return s.copy ? s.term->line(s.copy->row) : std::u32string{}; };
        const std::u32string was = at();
        feed(lines(0, 5));
        ok(was.starts_with(U"line ") && at() == was, "copy mode's cursor stays on its line as a full scrollback turns over");
        rt.press_key(Key::escape, Mods{});
        rt.press_key(Key::escape, Mods{});
        feed("\x1b" "c");
        settle();
    }
    {   // the input method: on without a click first, and its popup at the cursor
        const auto& m = rt.model();
        feed("\x1b[5;11H");
        settle();
        const Rect r = rt.window().text_input_caret();
        const float x = hand::detail::term_left(m) + m.metrics.origin_x + 10.0f * m.metrics.cell_w;
        const float y = hand::detail::term_top(m) + m.metrics.origin_y + 4.0f * m.metrics.cell_h;
        char what[160];
        std::snprintf(what, sizeof what, "the input method is on in a terminal nobody clicked, its popup at the cursor (%s; %.0f,%.0f, the cursor at %.0f,%.0f)",
                      rt.window().text_input_active() ? "on" : "off", static_cast<double>(r.origin.x), static_cast<double>(r.origin.y),
                      static_cast<double>(x), static_cast<double>(y));
        ok(rt.window().text_input_active() && std::abs(r.origin.x - x) < 1.5f && std::abs(r.origin.y - y) < 1.5f && r.size.y <= m.metrics.cell_h + 1.0f, what);
    }
    {   // a program that draws its own cursor hides the terminal's
        feed("\x1b[?25l");
        settle();
        const auto before = rt.window().read_pixels();
        rt.window().compose("\u3053\u3093");
        settle();
        ok(rt.window().read_pixels() != before, "a composition shows though the program hid the cursor");
        rt.window().commit("");
        feed("\x1b[?25h");
        settle();
    }
    {   // a picture stays in its pane when another has the focus
        const auto green = [&] {   // (a pane without the focus is faded back a little)
            const auto px = rt.window().read_pixels();
            std::size_t n = 0;
            for (std::size_t i = 0; i + 3 < px.size(); i += 4) n += px[i] < 60 && px[i + 1] > 180 && px[i + 2] < 60 ? 1 : 0;
            return n;
        };
        feed("\x1b[2J\x1b[H\x1b_Ga=T,f=24,s=1,v=1,c=10,r=5;AP8A\x1b\\");
        settle();
        const std::size_t focused = green();
        const SessionId first = rt.model().tab().sid;
        rt.press_key(Key::e, Mods{.shift = true, .ctrl = true});
        settle();
        const std::size_t other = green();
        ok(focused > 500 && rt.model().tab().sid != first && other + other / 20 >= focused,
           "a picture is still drawn once another pane has the focus (" + std::to_string(focused) + " px, then " + std::to_string(other) + ")");
        rt.press_key(Key::w, Mods{.shift = true, .ctrl = true});
        settle();
        feed("\x1b" "c");
        settle();
    }
}

}  // namespace hand::cli::checks

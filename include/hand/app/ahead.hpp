#pragma once
// hand::ahead -- what was typed is on the screen before its echo is: over the
// internet that is a third of a second later. This window's tabs on other
// machines have it, and the phone's app (hand-mobile).
//
// Nothing here knows what a program will do. A line has to echo a key first;
// from then on those still on their way are drawn after what is there. What the
// program prints is always what stands: a guess is only drawn over it, and one
// that does not come true is gone. Enter and every other key that is no
// character ends it, so what a password's prompt keeps to itself is never shown.

#include <hand/core/palette.hpp>
#include <hand/core/term.hpp>

#include <mayag/widget/terminal_view.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hand::ahead {

/// What is drawn over a row: so many characters before `at` gone, and these after them.
struct Over {
    int row = 0, rows = 0;   ///< of the screen's
    int at = 0, gone = 0;
    std::u32string more;
    bool drawn = false;      ///< the cursor there is a cell the program drew, and moves with what stands after it
    [[nodiscard]] int cursor() const noexcept { return at - gone + static_cast<int>(more.size()); }
    [[nodiscard]] std::uint64_t key() const { return ((std::hash<std::u32string>{}(more) * 131 + static_cast<std::uint64_t>(gone)) * 8191 + static_cast<std::uint64_t>(at) * 1021 + static_cast<std::uint64_t>(row)) | 1u; }
};

class Ahead {
  public:
    static constexpr int kNear = 30;                       ///< ms: an echo this soon needs no guess
    static constexpr std::int64_t kLate = 60, kMost = 5000;   ///< ...or one that is late; and nobody waits for one longer
    static constexpr std::size_t kKeys = 256;

    void drop() { const std::int64_t asked = asked_; *this = {}; asked_ = asked; }

    /// `bytes` go to the program in `t`.
    void typed(const Term& t, std::string_view bytes, std::int64_t now) {
        if (let_go(bytes)) return;
        std::u32string keys;
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            const auto b = static_cast<unsigned char>(bytes[i]);
            if (b == 0x7F || b == 0x08) keys += kBack;
            else if (b >= 0x20 && b < 0x7F) keys += static_cast<char32_t>(b);
            // (two bytes: Latin, Greek, Cyrillic. What may be two cells wide, or none, is not guessed at)
            else if (b >= 0xC3 && b <= 0xD4 && i + 1 < bytes.size() && !(b >= 0xCC && b <= 0xCD)) keys += static_cast<char32_t>(((b & 0x1F) << 6) | (static_cast<unsigned char>(bytes[++i]) & 0x3F));
            else return drop();
        }
        for (const char32_t c : keys) {
            if (keys_.empty() && (base_ < 0 || !find(carets(t), text_))) begin(t);
            if ((c == kBack && last().empty()) || keys_.size() >= kKeys) return drop();
            keys_.push_back({c, now});
        }
    }

    /// The program printed something. `trip`: ms there and back.
    void heard(const Term& t, std::int64_t now, int trip) {
        if (keys_.empty() || t.frame_held()) return;
        const std::vector<Caret> all = carets(t);
        if (base_ < 0 ? first(t, all) : next(all)) return;
        if (now - keys_.front().at <= std::clamp<std::int64_t>(std::int64_t{3} * trip, 1000, kMost)) return;
        if (std::u32string s = last(); base_ >= 0 && find(all, s)) { text_ = std::move(s); keys_.clear(); }   // (one typed and taken back)
        else drop();
    }

    /// What to draw now, if anything.
    [[nodiscard]] std::optional<Over> over(const Term& t, std::int64_t now, int trip) const {
        if (keys_.empty() || base_ < 0 || t.scroll_offset() != 0) return std::nullopt;
        const std::int64_t age = now - keys_.front().at;
        if ((trip < kNear && age < kLate) || age > kMost) return std::nullopt;
        const std::vector<Caret> all = carets(t);
        const Caret* c = find(all, text_);
        if (c == nullptr) return std::nullopt;
        const std::u32string s = last();
        const auto same = static_cast<std::size_t>(std::ranges::mismatch(text_, s).in1 - text_.begin());
        Over o{.row = static_cast<int>(c->row - top(t)), .rows = t.rows(), .at = c->col, .gone = static_cast<int>(text_.size() - same), .more = s.substr(same), .drawn = c->drawn};
        while (!o.more.empty() && o.cursor() >= t.cols()) o.more.pop_back();   // (how it goes on in the next row is the program's to say)
        return o.gone == 0 && o.more.empty() ? std::nullopt : std::optional{std::move(o)};
    }
    /// ms until over() says something else though nothing happened; 0: it will not.
    [[nodiscard]] int due(std::int64_t now) const {
        if (keys_.empty() || base_ < 0) return 0;
        const std::int64_t age = now - keys_.front().at;
        return static_cast<int>(age < kLate ? kLate - age : age <= kMost ? kMost - age + 1 : 0);
    }
    /// ...asked for once: 0 also when a timer that is no later was set for it.
    [[nodiscard]] int again(std::int64_t now) {
        if (asked_ <= now) asked_ = 0;
        const int ms = due(now);
        if (ms == 0 || (asked_ != 0 && asked_ <= now + ms)) return 0;
        asked_ = now + ms;
        return ms;
    }

  private:
    static constexpr char32_t kBack = 0x7F, kBlock = U'\u2588';
    struct Key { char32_t c; std::int64_t at; };
    /// Where typing goes, and the row it is in.
    struct Caret { std::int64_t row = 0; int col = 0; bool drawn = false; std::u32string line; };

    /// A key let go, as a program that asked for it hears it (kitty: CSI code;mods:3 u): it types nothing.
    [[nodiscard]] static bool let_go(std::string_view b) {
        const auto at = b.starts_with("\x1b[") ? b.find(':', std::min(b.find(';'), b.size())) : std::string_view::npos;
        return at != std::string_view::npos && at + 2 < b.size() && b[at + 1] == '3' && !(b[at + 2] >= '0' && b[at + 2] <= '9');
    }
    static void press(std::u32string& s, char32_t c) { if (c != kBack) s += c; else if (!s.empty()) s.pop_back(); }
    [[nodiscard]] std::u32string last() const { std::u32string s = text_; for (const Key& k : keys_) press(s, k.c); return s; }
    [[nodiscard]] static std::int64_t top(const Term& t) { return t.total_rows() - t.rows(); }

    /// The cursor. A program that hides it may draw one of its own: a block, or one cell in reverse. Which of those it
    /// is, what stands before it tells.
    [[nodiscard]] static std::vector<Caret> carets(const Term& t) {
        std::vector<Caret> all;
        if (const auto c = t.cursor(); c.visible || t.scroll_offset() != 0) { all.push_back({t.cursor_abs(), c.col, false, t.line(t.cursor_abs())}); return all; }
        const auto g = t.grid_at(top(t), t.rows());
        for (int r = 0; r < g.rows; ++r) {
            const auto& cells = g.lines[static_cast<std::size_t>(r)].cells;
            const auto is = [&](std::size_t i) { return i < cells.size() && (cells[i].text == "\u2588" || (cells[i].flags & mayag::dsl::term_attr::inverse) != 0); };
            for (std::size_t i = 1; i < cells.size(); ++i)
                if (is(i) && !is(i - 1) && !is(i + 1)) all.push_back({top(t) + r, static_cast<int>(i), true, t.line(top(t) + r)});
        }
        return all;
    }
    /// The one that `s` stands before, where the line began.
    [[nodiscard]] const Caret* find(const std::vector<Caret>& all, const std::u32string& s) const {
        const auto it = std::ranges::find_if(all, [&](const Caret& c) { return base_ >= 0 && c.col == base_ + static_cast<int>(s.size()) && c.line.size() >= static_cast<std::size_t>(c.col) && c.line.compare(static_cast<std::size_t>(base_), s.size(), s) == 0; });
        return it == all.end() ? nullptr : &*it;
    }

    void begin(const Term& t) {
        drop();
        was_top_ = top(t) + static_cast<std::int64_t>(t.trimmed_rows());
        for (int r = 0; r < t.rows(); ++r) was_.push_back(t.line(top(t) + r));
    }
    void echoed(std::u32string s, std::size_t upto) { text_ = std::move(s); keys_.erase(keys_.begin(), keys_.begin() + static_cast<std::ptrdiff_t>(upto)); }

    /// The first sign that this line echoes: what was typed stands before the cursor, and did not then (a cursor that
    /// only moves over a letter has not written it). A prompt that ends as a password begins, ": ", is none.
    bool first(const Term& t, const std::vector<Caret>& all) {
        std::u32string s, best;
        std::size_t upto = 0;
        for (std::size_t i = 0; i < keys_.size(); ++i) {
            press(s, keys_[i].c);
            if (!std::ranges::any_of(s, [](char32_t c) { return c >= 0x80 || (c >= U'0' && c <= U'9') || ((c | 0x20) >= U'a' && (c | 0x20) <= U'z'); })) continue;
            for (const Caret& c : all) {
                const auto n = s.size(), end = static_cast<std::size_t>(std::max(c.col, 0));
                if (end < n || c.line.size() < end || c.line.compare(end - n, n, s) != 0) continue;
                const std::int64_t row = c.row + static_cast<std::int64_t>(t.trimmed_rows()) - was_top_;
                if (row >= 0 && row < static_cast<std::int64_t>(was_.size()) && was_[static_cast<std::size_t>(row)].size() >= end && was_[static_cast<std::size_t>(row)].compare(end - n, n, s) == 0) continue;
                best = s;
                upto = i + 1;
                base_ = c.col - static_cast<int>(n);
                break;
            }
        }
        if (upto > 0) { echoed(std::move(best), upto); was_.clear(); }
        return upto > 0;
    }
    /// How much more of it is echoed. True: some is.
    bool next(const std::vector<Caret>& all) {
        std::u32string s = text_;
        if (find(all, s) != nullptr) return false;
        for (std::size_t i = 0; i < keys_.size(); ++i) { press(s, keys_[i].c); if (find(all, s) != nullptr) { echoed(std::move(s), i + 1); return true; } }
        // The line went on in another row, a word or a letter of it: known by its end, once there is enough of that.
        s = text_;
        std::size_t most = 2, upto = 0;
        std::u32string best;
        for (std::size_t i = 0; i < keys_.size(); ++i) {
            press(s, keys_[i].c);
            for (const Caret& c : all) {
                std::size_t n = 0;
                const auto end = std::min(static_cast<std::size_t>(std::max(c.col, 0)), c.line.size());
                while (n < end && n < s.size() && c.line[end - 1 - n] == s[s.size() - 1 - n]) ++n;
                if (n > most) { most = n; upto = i + 1; best = s.substr(s.size() - n); base_ = c.col - static_cast<int>(n); }
            }
        }
        if (upto > 0) echoed(std::move(best), upto);
        return upto > 0;
    }

    std::u32string text_;      ///< of this line, what is known to have been echoed
    std::vector<Key> keys_;    ///< ...and what is on its way
    int base_ = -1;            ///< the column it began in; -1: it has echoed nothing yet
    std::vector<std::u32string> was_;   ///< the screen as the first of them was typed, until it has
    std::int64_t was_top_ = 0;
    std::int64_t asked_ = 0;   ///< when again()'s timer goes off; 0: none is set
};

/// `o` on the grid, as the line will be: what stands after the cursor moves on,
/// but a shell's suggestion, which is fainter than text is, is written over.
inline void put(mayag::dsl::TermGrid& g, const Over& o, const Palette& p) {
    const int r = o.row + static_cast<int>(g.lines.size()) - o.rows;   // (a row more is in view above while it slides)
    if (r < 0 || r >= static_cast<int>(g.lines.size()) || o.gone > o.at || (!o.drawn && (g.cursor_row != r || g.cursor_col != o.at))) return;
    auto& row = g.lines[static_cast<std::size_t>(r)];
    auto& cells = row.cells;
    if (o.at >= static_cast<int>(cells.size()) || o.cursor() >= static_cast<int>(cells.size())) return;
    const auto blank = [&](std::size_t i) { return i >= cells.size() || cells[i].text == " " || cells[i].text.empty(); };
    const auto apart = [](std::uint32_t a, std::uint32_t b) { int d = 0; for (int s = 0; s < 24; s += 8) d += std::abs(static_cast<int>(a >> s & 0xFF) - static_cast<int>(b >> s & 0xFF)); return d; };
    // (bright black is what shells suggest in; or a colour of their own, as near the paper)
    const auto faint = [&](const mayag::dsl::TermCell& c) { return (c.flags & mayag::dsl::term_attr::dim) != 0 || (!c.default_fg && (c.fg == p.ansi[8] || apart(c.fg, p.bg) * 5 < apart(p.fg, p.bg) * 3)); };

    auto at = static_cast<std::size_t>(o.at);
    std::size_t end = at + (o.drawn ? 1 : 0);   // of what stands after the cursor: two blanks end it, a frame's side is no part of it
    while (end < cells.size() && !(blank(end) && blank(end + 1))) ++end;
    const mayag::dsl::TermCell none = [&] { mayag::dsl::TermCell c = end < cells.size() ? cells[end] : cells[at]; c.text = " "; c.width = 1; return c; }();
    if (!o.drawn && end > at && faint(cells[blank(at) ? at + 1 : at])) { for (std::size_t i = at; i < end; ++i) cells[i] = none; end = at; }
    mayag::dsl::TermCell pen = at > 0 ? cells[at - 1] : none;
    pen.width = 1;
    for (int i = 0; i < o.gone; ++i, --at, --end) {
        cells.erase(cells.begin() + static_cast<std::ptrdiff_t>(at) - 1);
        cells.insert(cells.begin() + static_cast<std::ptrdiff_t>(end) - 1, none);
    }
    for (const char32_t c : o.more) {
        pen.text = c < 0x80 ? std::string(1, static_cast<char>(c)) : std::string{static_cast<char>(0xC0 | (c >> 6)), static_cast<char>(0x80 | (c & 0x3F))};
        cells.erase(cells.begin() + static_cast<std::ptrdiff_t>(std::min(end, cells.size() - 1)));
        cells.insert(cells.begin() + static_cast<std::ptrdiff_t>(at), pen);
        ++at;
        end = std::min(end + 1, cells.size());
    }
    row.version = 0;   // (no longer the row the terminal numbered)
    if (!o.drawn) g.cursor_col = o.cursor();
}

}  // namespace hand::ahead

// hand::Term — toe ⇄ mayag. The only translation unit that includes toe.

#include <hand/core/term.hpp>
#include <hand/core/hint_scan.hpp>
#include <hand/core/platform.hpp>

#include <toe/input/keymap.hpp>
#include <toe/core/target.hpp>
#include <toe/term/pack.hpp>
#include <toe/term/update.hpp>
#include <mayag/core/target.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <variant>

namespace hand {

// toe reads the vector ISA itself (it stands alone); the rest of the stack
// reads it once below mayag (MAYAG_ISA_*). Here, the one file that sees both, they
// must be the same answer -- or the stack would have two.
static_assert(TOE_ISA_NEON == MAYAG_ISA_NEON && TOE_ISA_SSE2 == MAYAG_ISA_SSE2 && TOE_ISA_AVX2 == MAYAG_ISA_AVX2,
              "toe/core/target.hpp and mayag/core/target.hpp disagree about the vector ISA");
static_assert(TOE_OS_LINUX == MAYAG_OS_LINUX, "toe/core/target.hpp and mayag/core/target.hpp disagree about the OS");

using toe::term::Screen;
namespace dsl = mayag::dsl;

namespace {

toe::Rgb rgb_of(std::uint32_t v) {
    return toe::rgb(static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v));
}
std::uint32_t u32(toe::Rgb c) { return (std::uint32_t{c.r} << 16) | (std::uint32_t{c.g} << 8) | c.b; }

void put_utf8(std::string& s, char32_t cp) {
    if (cp < 0x80) s.push_back(static_cast<char>(cp));
    else if (cp < 0x800) { s.push_back(static_cast<char>(0xC0 | (cp >> 6))); s.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
    else if (cp < 0x10000) {
        s.push_back(static_cast<char>(0xE0 | (cp >> 12))); s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        s.push_back(static_cast<char>(0xF0 | (cp >> 18))); s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

toe::Modifiers mods_of(mayag::Mods m) {
    return {.ctrl = m.ctrl, .alt = m.alt, .shift = m.shift, .super = m.super, .caps_lock = m.caps_lock, .num_lock = m.num_lock};
}

/// The character a Latin key is named for ('a' for Key::a, '1' for n1): what
/// ctrl+key sends in legacy mode whatever the layout (ctrl+c on a Russian
/// keyboard is ^C). 0 for keys that aren't one.
char32_t key_char(mayag::Key key) {
    using K = mayag::Key;
    const auto k = static_cast<int>(key);
    if (k >= static_cast<int>(K::a) && k <= static_cast<int>(K::z)) return U'a' + static_cast<char32_t>(k - static_cast<int>(K::a));
    if (k >= static_cast<int>(K::n0) && k <= static_cast<int>(K::n9)) return U'0' + static_cast<char32_t>(k - static_cast<int>(K::n0));
    switch (key) {
        case K::space: return U' ';
        case K::minus: return U'-';          case K::equal: return U'=';
        case K::bracket_left: return U'[';   case K::bracket_right: return U']';
        case K::backslash: return U'\\';     case K::semicolon: return U';';
        case K::quote: return U'\'';         case K::comma: return U',';
        case K::period: return U'.';         case K::slash: return U'/';
        case K::grave: return U'`';
        default: return 0;
    }
}

/// A mayag key as the toe key a terminal reports: named keys by name (the
/// keypad's and the right-hand modifiers their own), character keys as the
/// text they type (`typed`), else the Latin character the key is named for,
/// else the layout's (`unshifted`). False: nothing to report.
bool toe_key(mayag::Key key, mayag::KeyLocation loc, char32_t typed, char32_t unshifted, toe::KeyEvent& ev) {
    using K = mayag::Key;
    using S = toe::SpecialKey;
    const auto special = [&](S s) { ev.key = s; return true; };
    const auto plus = [](S base, int n) { return static_cast<S>(static_cast<int>(base) + n); };
    const auto k = static_cast<int>(key);
    if (loc == mayag::KeyLocation::keypad) {
        if (k >= static_cast<int>(K::n0) && k <= static_cast<int>(K::n9)) return special(plus(S::Kp0, k - static_cast<int>(K::n0)));
        switch (key) {
            case K::period: return special(S::KpDecimal);     case K::slash: return special(S::KpDivide);
            case K::minus: return special(S::KpSubtract);     case K::equal: return special(S::KpEqual);
            case K::comma: return special(S::KpSeparator);    case K::enter: return special(S::KpEnter);
            case K::up: return special(S::KpUp);              case K::down: return special(S::KpDown);
            case K::left: return special(S::KpLeft);          case K::right: return special(S::KpRight);
            case K::home: return special(S::KpHome);          case K::end: return special(S::KpEnd);
            case K::page_up: return special(S::KpPageUp);     case K::page_down: return special(S::KpPageDown);
            case K::insert: return special(S::KpInsert);      case K::del: return special(S::KpDelete);
            default: break;
        }
    }
    const bool right = loc == mayag::KeyLocation::right;
    switch (key) {
        case K::enter: return special(S::Enter);
        case K::backspace: return special(S::Backspace);
        case K::tab: return special(S::Tab);
        case K::escape: return special(S::Escape);
        case K::up: return special(S::Up);
        case K::down: return special(S::Down);
        case K::left: return special(S::Left);
        case K::right: return special(S::Right);
        case K::home: return special(S::Home);
        case K::end: return special(S::End);
        case K::page_up: return special(S::PageUp);
        case K::page_down: return special(S::PageDown);
        case K::del: return special(S::Delete);
        case K::insert: return special(S::Insert);
        case K::kp_multiply: return special(S::KpMultiply);
        case K::kp_add: return special(S::KpAdd);
        case K::kp_begin: return special(S::KpBegin);
        case K::shift: return special(right ? S::RightShift : S::LeftShift);
        case K::ctrl: return special(right ? S::RightControl : S::LeftControl);
        case K::alt: return special(right ? S::RightAlt : S::LeftAlt);
        case K::super: return special(right ? S::RightSuper : S::LeftSuper);
        case K::hyper: return special(right ? S::RightHyper : S::LeftHyper);
        case K::meta: return special(right ? S::RightMeta : S::LeftMeta);
        case K::level3_shift: return special(S::IsoLevel3Shift);
        case K::level5_shift: return special(S::IsoLevel5Shift);
        case K::caps_lock: return special(S::CapsLock);
        case K::num_lock: return special(S::NumLock);
        case K::scroll_lock: return special(S::ScrollLock);
        case K::print_screen: return special(S::PrintScreen);
        case K::pause: return special(S::Pause);
        case K::menu: return special(S::Menu);
        case K::media_play_pause: return special(S::MediaPlayPause);
        case K::media_stop: return special(S::MediaStop);
        case K::media_next: return special(S::MediaTrackNext);
        case K::media_prev: return special(S::MediaTrackPrevious);
        case K::volume_down: return special(S::LowerVolume);
        case K::volume_up: return special(S::RaiseVolume);
        case K::volume_mute: return special(S::MuteVolume);
        default: break;
    }
    if (k >= static_cast<int>(K::f1) && k <= static_cast<int>(K::f12)) return special(plus(S::F1, k - static_cast<int>(K::f1)));
    if (k >= static_cast<int>(K::f13) && k <= static_cast<int>(K::f24)) return special(plus(S::F13, k - static_cast<int>(K::f13)));
    const char32_t c = typed != 0 ? typed : key_char(key) != 0 ? key_char(key) : unshifted;
    if (c == 0) return false;
    std::string t;
    put_utf8(t, c);
    ev.key = toe::TextInput{std::move(t)};
    return true;
}

/// One toe cell as a mayag cell: text (with combining marks), colours, attributes.
/// Colours are the program's, resolved through the palette and nothing else:
/// what a TUI paints is what it gets (only the view's faint, minimum-contrast
/// and distinguish settings touch the ink, never a ground).
void convert_cell(const Screen& s, const toe::term::Palette& pal, const toe::term::Cell& cell, dsl::TermCell& d, bool bold_bright) {
    using toe::term::Attr;
    using toe::term::has;
    if (cell.spacer()) {
        d.text.clear();
        d.width = 0;
    } else {
        d.text.clear();
        if (cell.cp == 0x10EEEE) {   // a kitty placeholder: the picture is drawn over it, not the glyph
            d.text = " ";
        } else {
            put_utf8(d.text, cell.cp == 0 ? U' ' : cell.cp);
            if (cell.marks != 0)
                for (char32_t m : s.marks_of(cell)) put_utf8(d.text, m);
        }
        d.width = cell.width;
    }
    const auto& pen = cell.pen;
    const bool bold = has(pen.attr, Attr::Bold);
    if (!pen.fg.is<toe::term::DefaultColor>()) {
        // bold is bright (xterm's boldColors): the 8 ANSI colours take their
        // bright twins; the default and every colour named exactly stay put
        auto fg = pen.fg;
        if (bold && bold_bright && fg.is<toe::term::IndexedColor>())
            if (const auto i = fg.as<toe::term::IndexedColor>()->index; i < 8) fg = toe::term::IndexedColor{static_cast<std::uint8_t>(i + 8)};
        d.fg = u32(pal.resolve(fg, true));
        d.default_fg = false;
    }
    if (!pen.bg.is<toe::term::DefaultColor>()) {
        d.bg = u32(pal.resolve(pen.bg, false));
        d.default_bg = false;
    }
    std::uint16_t f = 0;
    // bold's colour is settled above: the view never lightens it (exact)
    if (bold) f |= dsl::term_attr::bold | dsl::term_attr::exact;
    if (has(pen.attr, Attr::Faint)) f |= dsl::term_attr::dim;
    if (has(pen.attr, Attr::Italic)) f |= dsl::term_attr::italic;
    if (has(pen.attr, Attr::Reverse)) f |= dsl::term_attr::inverse;
    if (has(pen.attr, Attr::Hidden)) f |= dsl::term_attr::hidden;
    if (has(pen.attr, Attr::Strike)) f |= dsl::term_attr::strike;
    if (has(pen.attr, Attr::Overline)) f |= dsl::term_attr::overline;
    if (has(pen.attr, Attr::Blink)) f |= dsl::term_attr::blink;
    if (pen.fg.is<toe::term::TrueColor>()) f |= dsl::term_attr::rgb_fg;   // the program's exact choice: never adjusted
    if (pen.bg.is<toe::term::TrueColor>()) f |= dsl::term_attr::rgb_bg;
    if (cell.link != 0) {
        f |= dsl::term_attr::link;
        d.link = cell.link;
    }
    d.flags = f;
    if (has(pen.attr, Attr::Underline)) {
        d.ul_style = static_cast<dsl::TermUnderline>(std::clamp(static_cast<int>(pen.underline), 1, 5));
        if (!pen.underline_color.is<toe::term::DefaultColor>())
            d.ul_color = u32(pal.resolve(pen.underline_color, true)) | 0x01000000u;   // set, even when black
    }
}

}  // namespace

/// A command block whose rows still make sense (prompt <= output <= end). A
/// `clear` wipes the screen under a block's feet and leaves it pointing at
/// rows that now hold something else: those are not drawn, not jumped to.
bool block_valid(const toe::term::CommandBlock& b) {
    if (b.prompt_row < 0) return false;
    if (b.output_row >= 0 && b.output_row < b.prompt_row) return false;
    if (b.finished() && b.end_row >= 0 && b.end_row < std::max(b.prompt_row, b.output_row)) return false;
    return true;
}

struct Term::Impl {
    toe::term::Model m;
    /// Names this model's row tokens: toe's are unique within one Screen's
    /// life, and a Term swaps models (the pty-sized rewind) or replaces one
    /// wholesale (unpack) -- a token from the other must never match.
    /// Within one Term it only rises: a copy or a replacement takes one past
    /// the model on screen, so no model shown before shares it (a copy that
    /// is dropped unseen may lend its number to the next).
    std::uint64_t gen = 0;
    // the minimap while history GROWS (not yet at its cap): the total moves
    // every line, and every bucket's lines with it -- under a bucket's worth
    // of growth the history bins stand (the shift is under a pixel), so a
    // stream re-bins only the live tail, not the whole history, each line
    std::uint64_t mm_grow_key = 0;     ///< history's shape at the last full bin, but for its size
    std::int64_t mm_full_total = 0;    ///< total rows at the last full bin
    std::uint64_t mm_full_pushed = 0;  ///< toe's pushed_rows() then
    // A history line's coloured runs, by the line's ordinal (how many lines
    // were pushed before it: toe's pushed_rows() names it for as long as
    // history_rewrites() holds still). A full bin while history grows takes
    // its lines from here: without it every bucket's three lines were read
    // again, cell by cell, each time the history grew by a bucket's worth --
    // a stream in a tab not yet 10k lines old spent a third of each frame so.
    struct MmLine { std::int32_t n = -1; std::uint32_t first = 0, count = 0; };   ///< n: its cells that show; -1: not read yet
    struct MmRun { float x0, x1; std::uint32_t rgb; };
    std::vector<MmLine> mm_lines;      ///< from ordinal mm_line_base on
    std::vector<MmRun> mm_line_runs;
    std::uint64_t mm_line_base = 0;
    std::uint64_t mm_line_key = 0;     ///< what the runs depend on but the cells: palette, width, rewrites
    Impl(int cols, int rows, const Palette& pal, int scrollback, std::uint64_t entropy)
        : m(toe::term::Config{.default_fg = rgb_of(pal.fg), .default_bg = rgb_of(pal.bg), .word_separators = {},
                              .scrollback_lines = scrollback,
                              // ConPTY repaints the viewport after a resize: history
                              // brought down into it would be painted over (lost)
                              .pull_history_on_resize = !plat::pty_repaints_on_resize(),
                              .entropy = entropy},
            toe::Extent{cols, rows}) {
        // the scheme's 16 colours are the palette's first 16 slots
        auto& s = m.screen;
        // Passive mouse tracking (DECSET 2029): a program (zero's bar, a
        // shell with click-to-move) gets clicks while the wheel and selection
        // stay ours. zero asks for it by DECRQM; without it zero has to
        // grab the whole mouse and lend it back on each scroll.
        s.set_passive_mouse_capable(true);
        // The clipboard is hand's to give: a program's OSC 52 query and its
        // OSC 5522 reads come to the app (granted on a paste key, a paste
        // event's password, or by asking), never answered from toe's own copy.
        m.cfg.clipboard_host = true;
        s.set_clipboard_capable(true);
        // OSC 22: the shapes the window can show (CSS names, xterm's aliases)
        m.cfg.pointer_known = [](std::string_view n) { return mayag::cursor_named(n).has_value(); };
        set_base(s, pal);
    }
    /// The scheme as toe's configured palette: what OSC 104 / 110-119 and a
    /// reset (RIS) go back to, and what an unset OSC 12 / 17 / 19 query answers.
    static void set_base(Screen& s, const Palette& pal) {
        std::array<toe::Rgb, 16> ansi{};
        for (std::size_t i = 0; i < 16; ++i) ansi[i] = rgb_of(pal.ansi[i]);
        const auto opt = [](std::uint32_t v) { return v == kNoColor ? std::nullopt : std::optional{rgb_of(v)}; };
        s.set_base_palette(ansi, rgb_of(pal.fg), rgb_of(pal.bg), rgb_of(pal.cursor), rgb_of(pal.selection), opt(pal.selection_fg));
    }
    [[nodiscard]] std::int64_t abs_row(int vrow) const {
        // viewport row -> absolute row (history row 0 = oldest)
        const auto& s = m.screen;
        return static_cast<std::int64_t>(s.history_rows()) - s.scroll_offset() + vrow;
    }
};

Term::Term(int cols, int rows, const Palette& pal, int scrollback, std::uint64_t entropy)
    : p_(std::make_unique<Impl>(std::max(cols, 2), std::max(rows, 1), pal, scrollback, entropy)) {
    // Two tabs' toe row versions count from the same start: mix in who we
    // are (the session's entropy, and Impl's address, stable across moves)
    // so row 3 of one tab never passes for row 3 of another.
    std::uint64_t z = entropy ^ (reinterpret_cast<std::uintptr_t>(p_.get()) * 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    id_ = z ^ (z >> 31);
    pty_repaints_ = plat::pty_repaints_on_resize();
}
Term::~Term() = default;
Term::Term(Term&&) noexcept = default;
Term& Term::operator=(Term&&) noexcept = default;

void Term::mark_pty_sized() {
    pty_sized_ = std::make_unique<Impl>(*p_);
    pty_sized_->gen = p_->gen + 1;   // a copy diverges from here: its tokens are its own
    out_since_mark_.clear();
}

void Term::drop_pty_sized() noexcept {
    pty_sized_.reset();
    out_since_mark_.clear();
}

void Term::resize_for_pty(int cols, int rows) {
    cols = std::max(cols, 2);
    rows = std::max(rows, 1);
    // The drag's frames reshaped the live model; the pty never saw those
    // sizes. Its viewport still holds what it held at the last size it
    // heard -- so the model goes back to that moment, replays the output
    // that came since, and makes ONE resize to the size the pty now hears:
    // the rows its repaint paints are exactly the rows the screen keeps.
    if (pty_sized_ && !p_->m.screen.on_alt_screen()) {
        auto back = std::move(pty_sized_);
        (void)toe::term::feed_output(back->m, out_since_mark_);
        p_ = std::move(back);
        cmds_src_ = nullptr;   // a different model: its commands are rebuilt
        out_since_mark_.clear();
        ++epoch_; ++content_epoch_;
    }
    const bool armed = pty_repaints_;
    pty_repaints_ = false;   // this resize IS the one the pty hears: no snapshot
    resize(cols, rows);
    pty_repaints_ = armed;
}

int Term::cols() const { return p_->m.screen.size().cols; }
int Term::rows() const { return p_->m.screen.size().rows; }

Effects Term::feed(std::string_view bytes, std::int64_t now_ms) {
    Effects fx;
    if (bytes.empty()) return fx;
    ++epoch_; ++content_epoch_;
    if (pty_sized_) {   // the pty-sized model replays it when the pty hears the new size
        if (out_since_mark_.size() + bytes.size() < (8u << 20)) out_since_mark_.append(bytes);
        else drop_pty_sized();   // a flood during a drag: no rewind this time
    }
    const bool was_open = frame_open();
    for (auto& c : toe::term::feed_output(p_->m, bytes, now_ms)) {
        std::visit([&](auto& x) {
            using T = std::decay_t<decltype(x)>;
            if constexpr (std::is_same_v<T, toe::WriteChild>) fx.reply += x.bytes;
            else if constexpr (std::is_same_v<T, toe::SetTitle>) { fx.title = std::move(x.title); fx.title_set = true; }
            else if constexpr (std::is_same_v<T, toe::SetClipboard>) { fx.clipboard = std::move(x.text); fx.clipboard_set = true; }
            else if constexpr (std::is_same_v<T, toe::RingBell>) fx.bell = true;
            else if constexpr (std::is_same_v<T, toe::Notify>)
                fx.notes.push_back(Note{.title = std::move(x.title), .body = std::move(x.body), .id = std::move(x.id),
                                        .when = static_cast<Note::When>(x.when), .urgency = x.urgency,
                                        .close = x.close, .expire_ms = x.expire_ms});
            else if constexpr (std::is_same_v<T, toe::Progress>)
                fx.progress = Progress{.state = static_cast<Progress::State>(x.state), .percent = x.percent};
            else if constexpr (std::is_same_v<T, toe::ClipboardRead>)
                fx.clip_asks.push_back(ClipAsk{.kitty = x.kitty, .targets = std::move(x.targets), .mimes = std::move(x.mimes),
                                               .primary = x.primary, .id = std::move(x.id), .pw = std::move(x.pw),
                                               .name = std::move(x.name), .bel = x.bel});
            else if constexpr (std::is_same_v<T, toe::ClipboardWrite>)
                fx.clip_puts.push_back(ClipPut{.items = std::move(x.items), .aliases = std::move(x.aliases), .primary = x.primary,
                                               .id = std::move(x.id)});
        }, c);
    }
    // DEC 2026: a frame left open by this chunk is held (frame_held) until it
    // closes; a closed one is what the cursor shows from now on
    if (frame_open()) {
        if (!was_open) { ++frames_opened_; frame_late_ = false; }
    } else {
        frame_late_ = false;
        const auto& s = p_->m.screen;
        shown_cursor_ = {s.cursor().col.get(), s.cursor().row.get(), s.cursor_shown() && s.cursor_visible()};
    }
    return fx;
}

std::string Term::pack() const { return toe::term::pack(p_->m); }
std::uint64_t Term::unfinished() const noexcept { return p_->m.parser.unfinished(); }

std::pair<int, int> Term::pack_size(std::string_view packed) noexcept {
    const toe::Extent e = toe::term::pack_size(packed);
    return {e.cols, e.rows};
}

bool Term::unpack(std::string_view packed) {
    const int c = cols(), r = rows();
    drop_pty_sized();   // the screen is replaced wholesale: nothing to rewind to
    const bool ok = toe::term::unpack(p_->m, packed);
    ++p_->gen;   // a new name for its tokens
    ++epoch_; ++content_epoch_;
    const auto& s = p_->m.screen;
    shown_cursor_ = {s.cursor().col.get(), s.cursor().row.get(), s.cursor_shown() && s.cursor_visible()};
    resize(c, r);   // this window's grid, whatever size the pack was made at
    return ok;
}

void Term::resize(int cols, int rows) {
    cols = std::max(cols, 2);
    rows = std::max(rows, 1);
    if (cols == this->cols() && rows == this->rows()) return;
    // a pty that repaints: keep the model it last saw, before the first
    // reshape it will not hear of (see resize_for_pty)
    if (pty_repaints_ && !pty_sized_ && !p_->m.screen.on_alt_screen()) mark_pty_sized();
    // what this re-wrap costs: the screen's cells (history is logical lines
    // in toe and is never re-wrapped, whatever its size)
    reflowed_cells_ += static_cast<std::uint64_t>(this->rows()) * static_cast<std::uint64_t>(this->cols());
    toe::term::resize(p_->m, toe::Extent{cols, rows});   // prompt-safe rewrap + command rows follow
    ++epoch_; ++content_epoch_;
}

// ── keys ───────────────────────────────────────────────────────────────────

std::string Term::set_palette(const Palette& pal) {
    auto& s = p_->m.screen;
    Impl::set_base(s, pal);   // a new scheme: the app's own colours (OSC 4/10/11...) give way to it
    p_->m.cfg.default_fg = rgb_of(pal.fg);
    p_->m.cfg.default_bg = rgb_of(pal.bg);
    ++epoch_; ++content_epoch_; ++palette_epoch_;
    return s.take_color_scheme_report();   // mode 2031: nvim, helix... re-read the paper
}

Term::Overrides Term::overrides() const {
    const auto& s = p_->m.screen;
    const auto& pal = s.palette();
    Overrides o;
    const auto u = [](toe::Rgb c) { return u32(c); };
    if (pal.overridden(10)) o.fg = u(pal.default_fg());
    if (pal.overridden(11)) o.bg = u(pal.default_bg());
    if (pal.overridden(12)) o.cursor = u(pal.cursor_color());
    if (pal.overridden(17) && pal.selection_bg()) o.selection = u(*pal.selection_bg());
    if (pal.overridden(19) && pal.selection_fg()) o.selection_fg = u(*pal.selection_fg());
    o.reverse = s.reverse_video();
    return o;
}

void Term::set_bold_is_bright(bool on) {
    if (bold_bright_ == on) return;
    bold_bright_ = on;
    ++epoch_; ++content_epoch_; ++palette_epoch_;   // every row's colours: drawn again
}

void Term::set_prompt_protect(bool on) { p_->m.cfg.protect_prompt_on_resize = on; }

void Term::set_scrollback(int lines) {
    lines = std::max(lines, 0);
    if (static_cast<std::size_t>(lines) == p_->m.screen.max_history()) return;
    toe::term::set_max_history(p_->m, static_cast<std::size_t>(lines));
    p_->m.cfg.scrollback_lines = lines;
    ++epoch_;
}

std::string Term::encode_key(mayag::Key key, mayag::Mods mods) const {
    return encode_key(mayag::KeyEvent{key, mods});
}

int Term::kitty_flags() const { return p_->m.screen.kitty_keyboard_flags(); }

std::string Term::encode_key(const mayag::KeyEvent& k) const {
    const int flags = kitty_flags();
    const bool all = (flags & 0x08) != 0;
    const bool modified = k.mods.ctrl || k.mods.alt;
    // A key that types, unmodified, is typed by its TextEvent -- unless the
    // program asked for every key as an escape code.
    if (k.text != 0 && !all && !modified && !k.mods.super) return {};
    toe::KeyEvent ev;
    ev.mods = mods_of(k.mods);
    ev.kind = k.repeat ? toe::KeyEvent::Kind::repeat : toe::KeyEvent::Kind::press;
    if (!toe_key(k.key, k.location, k.text, k.unshifted, ev)) return {};
    if (std::holds_alternative<toe::TextInput>(ev.key) && !all) {
        // a character key with nothing held: its TextEvent (a backend that
        // doesn't say what a key types still sends one); super+key has no
        // legacy encoding (the disambiguated one is CSI <key>;9 u)
        if (!modified && !(k.mods.super && (flags & 0x01) != 0)) return {};
    }
    ev.code = k.unshifted;
    ev.shifted = k.shifted;
    ev.base_layout = k.base;
    const auto& s = p_->m.screen;
    const toe::KeyContext ctx{.app_cursor_keys = s.app_cursor_keys(), .kitty_flags = s.kitty_keyboard_flags()};
    toe::KeyBuf buf{};
    const auto out = toe::encode_key(ev, ctx, buf);
    return std::string{out.begin(), out.end()};
}

std::string Term::encode_key_up(const mayag::KeyUpEvent& k) const {
    const auto& s = p_->m.screen;
    if ((s.kitty_keyboard_flags() & 0x02) == 0) return {};   // releases only when asked for
    toe::KeyEvent ev;
    ev.mods = mods_of(k.mods);
    ev.kind = toe::KeyEvent::Kind::release;
    if (!toe_key(k.key, k.location, 0, k.unshifted, ev)) return {};
    ev.code = k.unshifted;
    ev.shifted = k.shifted;
    ev.base_layout = k.base;
    const toe::KeyContext ctx{.app_cursor_keys = s.app_cursor_keys(), .kitty_flags = s.kitty_keyboard_flags()};
    toe::KeyBuf buf{};
    const auto out = toe::encode_key(ev, ctx, buf);
    return std::string{out.begin(), out.end()};
}

std::string Term::encode_text(std::string_view utf8, mayag::Mods mods) const {
    if (utf8.empty()) return {};
    toe::KeyEvent ev;
    ev.key = toe::TextInput{std::string{utf8}};
    ev.mods = mods_of(mods);
    ev.mods.shift = false;   // the text already carries shift
    const auto& s = p_->m.screen;
    const toe::KeyContext ctx{.app_cursor_keys = s.app_cursor_keys(), .kitty_flags = s.kitty_keyboard_flags()};
    toe::KeyBuf buf{};
    const auto out = toe::encode_key(ev, ctx, buf);
    if (out.empty()) return std::string{utf8};   // long IME commits: plain UTF-8
    return std::string{out.begin(), out.end()};
}

std::string Term::encode_paste(std::string_view utf8) const {
    std::string body;
    body.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        const char ch = utf8[i];
        const auto b = static_cast<unsigned char>(ch);
        if (ch == '\n' || ch == '\r') {   // a line ends once, whoever wrote it: \r\n was Enter twice
            if (ch == '\r' && i + 1 < utf8.size() && utf8[i + 1] == '\n') ++i;
            body.push_back('\r');
            continue;
        }
        // never let a paste end the bracket early, nor be a ^C or ^D to the tty
        // under it: bracketed or not, that acts on them before the program reads
        if ((b < 0x20 && ch != '\t') || b == 0x7f) continue;
        if (b == 0xc2) {   // (U+009B: ESC [ in one character -- and no half of one that could make it once something between is gone)
            const auto next = i + 1 < utf8.size() ? static_cast<unsigned char>(utf8[i + 1]) : 0;
            if (next == 0x9b) ++i;
            if (next == 0x9b || (next & 0xc0) != 0x80) continue;
        }
        body.push_back(ch);
    }
    if (p_->m.screen.bracketed_paste()) return "\x1b[200~" + body + "\x1b[201~";
    return body;
}

std::string Term::encode_focus(bool focused) const { return std::string{p_->m.screen.report_focus(focused)}; }

// ── mouse ──────────────────────────────────────────────────────────────────

bool Term::mouse_reporting() const { return p_->m.screen.mouse_mode() != Screen::MouseMode::off; }
bool Term::mouse_passive() const { return p_->m.screen.passive_mouse() && mouse_reporting(); }
bool Term::mouse_any_motion() const { return p_->m.screen.mouse_mode() == Screen::MouseMode::any; }
std::optional<mayag::CursorShape> Term::pointer_shape() const {
    const auto& n = p_->m.screen.pointer_shape();
    if (n.empty()) return std::nullopt;
    return mayag::cursor_named(n);
}

std::string Term::encode_mouse(int button, int col, int row, bool press, bool motion, mayag::Mods mods, bool handled) const {
    const auto& s = p_->m.screen;
    const auto mode = s.mouse_mode();
    if (mode == Screen::MouseMode::off) return {};
    if (motion && mode != Screen::MouseMode::button && mode != Screen::MouseMode::any) return {};
    if (!press && !motion && mode == Screen::MouseMode::x10) return {};
    int cb = button;
    if (motion) cb += 32;
    if (mods.shift) cb += 4;
    if (mods.alt) cb += 8;
    if (mods.ctrl) cb += 16;
    char buf[64];
    if (s.mouse_sgr()) {
        // passive tracking (2029) adds a fourth field: 1 when the terminal
        // acted on the event itself (a selection), so the app leaves it be
        const int n = s.passive_mouse()
            ? std::snprintf(buf, sizeof buf, "\x1b[<%d;%d;%d;%d%c", cb, col + 1, row + 1, handled ? 1 : 0, press || motion ? 'M' : 'm')
            : std::snprintf(buf, sizeof buf, "\x1b[<%d;%d;%d%c", cb, col + 1, row + 1, press || motion ? 'M' : 'm');
        return std::string(buf, static_cast<std::size_t>(n));
    }
    if (!press && !motion) cb = 3;   // legacy release
    const auto enc = [](int v) { return static_cast<char>(std::min(v + 32, 255)); };
    return std::string{"\x1b[M"} + enc(cb) + enc(col + 1) + enc(row + 1);
}

// ── scrollback + selection ─────────────────────────────────────────────────

void Term::scroll(int lines) { p_->m.screen.scroll(lines); ++epoch_; }
void Term::scroll_to_bottom() { if (p_->m.screen.scroll_offset() != 0) { p_->m.screen.scroll_to_bottom(); ++epoch_; } }
bool Term::alt_screen() const { return p_->m.screen.on_alt_screen(); }
bool Term::frame_open() const { return p_->m.screen.sync_active(); }
bool Term::scrolls_whole_screen() const {
    const auto cs = p_->m.screen.cursor_state();
    return cs.top == 0 && cs.bottom == p_->m.screen.size().rows - 1 && !cs.lr_margins;
}
int Term::scroll_offset() const { return p_->m.screen.scroll_offset(); }
int Term::history() const { return p_->m.screen.history_rows(); }

void Term::select_begin(int col, int row, int clicks, bool block) {
    auto& s = p_->m.screen;
    const Screen::AbsPos at{p_->abs_row(row), std::clamp(col, 0, cols() - 1)};
    if (block) s.selection_begin(at, Screen::SelectMode::block);
    else if (clicks >= 3) s.selection_line(at);
    else if (clicks == 2) s.selection_word(at);
    else s.selection_begin(at, Screen::SelectMode::character);
    ++epoch_;
}
void Term::select_extend(int col, int row) {
    p_->m.screen.selection_extend({p_->abs_row(row), std::clamp(col, 0, cols() - 1)});
    ++epoch_;
}
void Term::select_edges(std::int64_t ar, int ae, std::int64_t hr, int he) {
    auto& s = p_->m.screen;
    const int n = cols();
    ae = std::clamp(ae, 0, n);
    he = std::clamp(he, 0, n);
    const bool fwd = hr > ar || (hr == ar && he >= ae);
    std::int64_t r0 = fwd ? ar : hr, r1 = fwd ? hr : ar;
    int e0 = fwd ? ae : he, e1 = fwd ? he : ae;
    // first cell: the one after edge e0; last: the one before edge e1
    if (e0 >= n) { ++r0; e0 = 0; }
    int c1 = e1 - 1;
    if (c1 < 0) { --r1; c1 = n - 1; }
    if (r1 < r0 || (r1 == r0 && c1 < e0)) {   // no cell between the edges: nothing selected
        if (s.has_selection()) { s.selection_clear(); ++epoch_; }
        return;
    }
    s.selection_begin({r0, e0}, Screen::SelectMode::character);
    s.selection_extend({r1, c1});
    ++epoch_;
}
void Term::select_abs(std::int64_t r0, int c0, std::int64_t r1, int c1, int mode) {
    auto& s = p_->m.screen;
    const Screen::AbsPos a{r0, std::clamp(c0, 0, cols() - 1)}, b{r1, std::clamp(c1, 0, cols() - 1)};
    if (mode == 1) s.selection_line(a);
    else s.selection_begin(a, mode == 2 ? Screen::SelectMode::block : Screen::SelectMode::character);
    s.selection_extend(b);
    ++epoch_;
}

Term::SelInfo Term::selection_info() const {
    const auto& s = p_->m.screen;
    SelInfo i;
    const auto r = s.selection_range();
    if (!r) return i;
    i.any = true;
    i.block = s.selection_mode() == Screen::SelectMode::block;
    i.lines_mode = s.selection_mode() == Screen::SelectMode::line;
    i.r0 = r->first.row; i.c0 = r->first.col;
    i.r1 = r->second.row; i.c1 = r->second.col;
    i.lines = static_cast<int>(i.r1 - i.r0 + 1);
    for (unsigned char ch : s.selected_text()) i.chars += (ch & 0xC0) != 0x80 ? 1 : 0;
    return i;
}

bool Term::wrapped(std::int64_t abs) const { return p_->m.screen.wrapped_abs(abs); }

std::int64_t Term::view_to_abs(int row) const { return p_->m.screen.viewport_to_abs(row); }

std::u32string Term::line(std::int64_t abs) const {
    std::u32string out;
    for (const auto& c : p_->m.screen.abs_row_cells(abs)) out.push_back(c.spacer() ? U'\0' : (c.cp == 0 ? U' ' : c.cp));
    return out;
}

bool Term::bracketed() const { return p_->m.screen.bracketed_paste(); }
bool Term::paste_events() const { return p_->m.screen.paste_events(); }

void Term::select_clear() { if (p_->m.screen.has_selection()) { p_->m.screen.selection_clear(); ++epoch_; } }
bool Term::has_selection() const { return p_->m.screen.has_selection(); }
std::string Term::selection_text() const { return p_->m.screen.selected_text(); }

// ── links + search ────────────────────────────────────────────────────────────

std::string Term::link_at(int col, int row) const {
    const auto& s = p_->m.screen;
    if (col < 0 || row < 0 || col >= cols() || row >= rows()) return {};
    if (auto u = s.link_at(row, col); !u.empty()) return std::string{u};
    return std::string{s.url_at(row, col)};
}

bool Term::hover(int col, int row) {
    const bool changed = p_->m.screen.set_hover(row, col);
    if (changed) ++epoch_;
    return changed;
}

std::size_t Term::search(std::string_view query) {
    // smart case: an upper-case letter makes it case-sensitive
    bool cs = false;
    for (char ch : query) cs = cs || (ch >= 'A' && ch <= 'Z');
    ++epoch_;
    if (query.empty()) { p_->m.screen.search_clear(); return 0; }
    return p_->m.screen.search(query, cs);
}
void Term::search_next() { p_->m.screen.search_next(); ++epoch_; }
void Term::search_prev() { p_->m.screen.search_prev(); ++epoch_; }
void Term::search_clear() { p_->m.screen.search_clear(); ++epoch_; }
std::size_t Term::search_count() const { return p_->m.screen.search_count(); }
std::size_t Term::search_current() const { return p_->m.screen.search_current(); }
std::vector<std::int64_t> Term::search_rows() const {
    std::vector<std::int64_t> v;
    for (const auto& mt : p_->m.screen.search_matches())
        if (v.empty() || v.back() != mt.start.row) v.push_back(mt.start.row);
    return v;
}
std::int64_t Term::search_current_row() const {
    const std::size_t at = search_current();
    return at == 0 ? -1 : p_->m.screen.search_matches()[at - 1].start.row;
}
std::uint64_t Term::trimmed_rows() const noexcept { return p_->m.screen.trimmed_rows(); }

// ── shell integration ─────────────────────────────────────────────────────────────────

namespace {
/// OSC 7 "file://host/path%20x" -> "/path x".
std::string uri_to_path(std::string w) {
    if (w.rfind("file://", 0) == 0) {
        w = w.substr(7);
        const auto slash = w.find('/');
        w = slash == std::string::npos ? std::string{} : w.substr(slash);   // drop the host
    }
    // percent-decode (a % that starts no escape is itself: a shell that sends its folder as it is)
    std::string out;
    for (std::size_t i = 0; i < w.size(); ++i) {
        unsigned byte = 0;
        const char* const at = w.data() + i;
        if (w[i] == '%' && i + 2 < w.size() && std::from_chars(at + 1, at + 3, byte, 16).ptr == at + 3) {
            out.push_back(static_cast<char>(byte));
            i += 2;
        } else out.push_back(w[i]);
    }
    // "/C:/Users/x" (a Windows shell's file://HOST/C:/Users/x) is C:/Users/x
    if (out.size() >= 3 && out[0] == '/' && std::isalpha(static_cast<unsigned char>(out[1])) && out[2] == ':') out.erase(0, 1);
    return out;
}
}  // namespace

namespace {
Term::Command command_of(const toe::term::CommandBlock& b) {
    Term::Command c;
    c.id = b.id;
    c.prompt_row = b.prompt_row;
    c.output_row = b.output_row;
    c.end_row = b.end_row;
    c.ran = b.output_row >= 0;
    c.finished = b.finished();
    c.exit_code = b.exit_code.value_or(0);
    c.duration_ms = b.duration_ms();
    c.start_ms = b.start_ms;
    c.cwd = uri_to_path(b.cwd);
    return c;
}
}  // namespace

const std::vector<Term::Command>& Term::commands() const {
    // Blocks hold absolute rows that only move through the log itself (a
    // remap on resize bumps its generation); the model is swapped wholesale
    // by resize_for_pty, hence the source too.
    const auto& log = p_->m.commands;
    if (cmds_gen_ == log.generation() && cmds_src_ == p_.get()) return cmds_;
    cmds_.clear();
    for (const auto& b : log.blocks())
        if (block_valid(b)) cmds_.push_back(command_of(b));
    cmds_gen_ = log.generation();
    cmds_src_ = p_.get();
    return cmds_;
}

std::vector<Term::Command> Term::finished_since(std::uint64_t after) const {
    std::vector<Command> v;
    const auto& bs = p_->m.commands.blocks();   // newest last, ids rising
    for (auto it = bs.rbegin(); it != bs.rend() && it->id > after; ++it)
        if (block_valid(*it) && it->finished() && it->output_row >= 0) v.push_back(command_of(*it));
    std::reverse(v.begin(), v.end());
    return v;
}

namespace {
std::string trim(std::string s) {
    const auto b = s.find_first_not_of(" \t\n");
    const auto e = s.find_last_not_of(" \t\n");
    return b == std::string::npos ? std::string{} : s.substr(b, e - b + 1);
}
}  // namespace

std::string Term::command_text(const Command& c) const {
    for (const auto& b : p_->m.commands.blocks()) {
        if (!block_valid(b)) continue;
        if (b.id != c.id) continue;
        if (!b.line.empty()) return trim(b.line);   // as it was typed, whatever stands on those rows now
        if (b.input_row < 0 || b.output_row < 0) return {};
        return trim(p_->m.screen.text_between_abs(b.input_row, std::max(b.output_row, b.input_row + 1), b.input_col));
    }
    return {};
}

std::string Term::output_text(const Command& c) const {
    if (c.output_row < 0) return {};
    const std::int64_t end = c.end_row >= 0 ? c.end_row : p_->m.screen.total_rows();
    return trim(p_->m.screen.text_between_abs(c.output_row, end));
}

bool Term::jump_prompt(int dir) {
    auto& s = p_->m.screen;
    const std::int64_t top = s.viewport_to_abs(0);
    std::int64_t best = -1;
    for (const auto& b : p_->m.commands.blocks()) {
        if (!block_valid(b)) continue;
        const std::int64_t r = b.prompt_row;
        if (r < 0) continue;
        if (dir < 0 && r < top && (best < 0 || r > best)) best = r;
        if (dir > 0 && r > top && (best < 0 || r < best)) best = r;
    }
    if (best < 0) {
        if (dir > 0 && s.scroll_offset() != 0) { s.scroll_to_bottom(); ++epoch_; return true; }
        return false;
    }
    s.scroll_to_abs_row(best, 0);
    ++epoch_;
    return true;
}

std::string Term::cwd() const { return uri_to_path(p_->m.working_dir); }

std::string Term::cwd_host() const {
    const std::string& w = p_->m.working_dir;
    if (w.rfind("file://", 0) != 0) return {};
    const auto slash = w.find('/', 7);
    return w.substr(7, slash == std::string::npos ? std::string::npos : slash - 7);
}

Term::ScrollInfo Term::scroll_info() const {
    const auto& s = p_->m.screen;
    return {s.history_rows() + s.size().rows, s.history_rows() - s.scroll_offset(), s.size().rows};
}

const std::vector<dsl::ScrollbackRun>& Term::minimap(int buckets) const {
    const auto& s = p_->m.screen;
    // content epochs only move on output/resize, not on scrolling: key on the
    // ring's size too, so a glide through history never re-bins
    const std::uint64_t key = (static_cast<std::uint64_t>(content_epoch_) * 1000003u) ^
                              (static_cast<std::uint64_t>(s.total_rows()) << 20) ^ static_cast<std::uint64_t>(buckets);
    if (key == mm_key_) return mm_;
    mm_buckets_ = buckets;
    const std::int64_t total = s.total_rows();
    if (total <= 0 || buckets <= 0) {
        mm_.clear(); mm_bins_.clear();
        mm_key_ = key; mm_hist_key_ = 0; mm_hist_runs_ = 0; ++mm_version_;
        return mm_;
    }
    // Typing changes the live rows, never the history (toe's history_epoch
    // holds still until a line scrolls in -- property-tested in toe's
    // damage_test). So only the buckets that sample a live row are re-binned;
    // the rest, the whole of a 10k-line history, stays as it was.
    const std::int64_t hist = s.history_rows();
    const std::uint64_t hist_key = (s.history_epoch() * 0x9E3779B97F4A7C15ull) ^ (palette_epoch_ << 48) ^
                                   (s.palette_epoch() << 32) ^ (static_cast<std::uint64_t>(total) << 8) ^
                                   static_cast<std::uint64_t>(buckets) ^ (static_cast<std::uint64_t>(s.size().cols) << 40);
    // Everything about history but its content: while this holds and toe
    // reports no rewrite, history only SLID by the rows pushed since -- a
    // full history streaming an agent's output, every line. Then the bins
    // shift instead of all being re-read (every bucket, three rows each, on
    // every new line: the minimap cost more than the rest of the frame).
    const std::uint64_t shape_key = (palette_epoch_ << 48) ^ (s.palette_epoch() << 32) ^ (static_cast<std::uint64_t>(total) << 8) ^
                                    static_cast<std::uint64_t>(buckets) ^ (static_cast<std::uint64_t>(s.size().cols) << 40) ^
                                    (s.history_rewrites() * 0xD6E8FEB86659FD93ull);
    // A line a bucket (a history shorter than the strip): a new line is one
    // more bucket, and every bin of a history row stands wherever it was.
    const bool line_each = buckets == total;
    const std::uint64_t grow_key = (palette_epoch_ << 48) ^ (s.palette_epoch() << 32) ^ static_cast<std::uint64_t>(line_each ? 0 : buckets) ^
                                   (static_cast<std::uint64_t>(s.size().cols) << 40) ^ (s.history_rewrites() * 0xD6E8FEB86659FD93ull);
    int from = 0;
    bool slid = false;
    bool grew = false;
    // the live tail as it was: its bins are taken again by their rows' tokens,
    // and an identical one keeps the version
    std::vector<dsl::ScrollbackRun> old_tail(mm_.begin() + static_cast<std::ptrdiff_t>(std::min(mm_hist_runs_, mm_.size())), mm_.end());
    std::vector<MinimapBin> old_bins;
    old_bins.swap(mm_bins_);
    mm_bins_.reserve(old_bins.size() + 1);
    if (hist_key != mm_hist_key_ && shape_key == mm_shape_key_ && mm_live_bucket_ < buckets + 1) {
        // whole buckets slid off the top: drop their runs, renumber the rest,
        // and bin only what moved into history since. Under a bucket's worth
        // of lines: the bins stand (a sub-bucket shift is under a pixel).
        const std::int64_t d = static_cast<std::int64_t>(s.pushed_rows() - mm_pushed_);
        const int k = static_cast<int>(std::min<std::int64_t>(d * buckets / std::max<std::int64_t>(total, 1), buckets));
        if (k < mm_live_bucket_) {
            mm_.resize(mm_hist_runs_);
            if (k > 0) {
                const auto keep = std::find_if(mm_.begin(), mm_.end(), [k](const dsl::ScrollbackRun& r) { return r.row >= k; });
                mm_.erase(mm_.begin(), keep);
                for (auto& r : mm_) r.row -= k;
                mm_hist_runs_ = mm_.size();
                mm_pushed_ += static_cast<std::uint64_t>(static_cast<std::int64_t>(k) * total / buckets);
                slid = true;
            }
            from = mm_live_bucket_ - k;
            mm_hist_key_ = hist_key;
        }
    }
    if (from > 0 || slid) {
        // set above: shifted, or nothing to shift yet
    } else if (hist_key == mm_hist_key_) {
        from = mm_live_bucket_;
        mm_.resize(mm_hist_runs_);
    } else if (grow_key == p_->mm_grow_key && total > p_->mm_full_total && (line_each || (total - p_->mm_full_total) * buckets < total) &&
               static_cast<std::uint64_t>(total - p_->mm_full_total) == s.pushed_rows() - p_->mm_full_pushed && mm_live_bucket_ <= buckets) {
        // history only grew (every pushed row kept), by under a bucket's
        // worth since the last full bin (or a line each: by any number): its
        // bins stand; the live tail, and the buckets the new history rows
        // fell into, are binned afresh
        from = mm_live_bucket_;
        grew = true;
        mm_.resize(mm_hist_runs_);
        mm_hist_key_ = hist_key;
        mm_shape_key_ = shape_key;
        mm_pushed_ = s.pushed_rows();   // growth shifted nothing: a later slide counts evictions only
        int live = buckets;
        for (int b = from; b < buckets; ++b) {
            const std::int64_t l0 = total * b / buckets, l1 = std::max(total * (b + 1) / buckets, l0 + 1);
            if (std::min(l1, l0 + 3) > hist) { live = b; break; }
        }
        mm_live_bucket_ = live;
    } else {
        mm_.clear();
        mm_hist_key_ = hist_key;
        mm_shape_key_ = shape_key;
        mm_pushed_ = s.pushed_rows();
        p_->mm_grow_key = grow_key;
        p_->mm_full_total = total;
        p_->mm_full_pushed = s.pushed_rows();
        // the first bucket whose sampled lines (up to three from its start) reach a live row
        mm_live_bucket_ = buckets;
        for (int b = 0; b < buckets; ++b) {
            const std::int64_t l0 = total * b / buckets, l1 = std::max(total * (b + 1) / buckets, l0 + 1);
            if (std::min(l1, l0 + 3) > hist) { mm_live_bucket_ = b; break; }
        }
    }
    mm_key_ = key;
    const auto& pal = s.palette();
    const std::uint32_t def = u32(pal.default_fg());
    const float cols = static_cast<float>(std::max(s.size().cols, 1));
    // A bin of live rows is named by their tokens (toe's row_version: equal
    // tokens, equal cells, and a row that scrolls takes its own along), so a
    // keystroke re-reads the row it is on, not the whole screen.
    const auto mix = [](std::uint64_t z) { z = (z ^ (z >> 31)) * 0x7FB5D329728EA185ull; return z ^ (z >> 27); };
    const std::uint64_t seed = mix(mix(mix(mix(palette_epoch_) + s.palette_epoch()) + p_->gen) + static_cast<std::uint64_t>(s.size().cols));
    {
        const std::uint64_t line_key = mix(seed + s.history_rewrites() * 0xD6E8FEB86659FD93ull) | 1u;
        const std::uint64_t oldest = s.pushed_rows() - std::min<std::uint64_t>(s.pushed_rows(), static_cast<std::uint64_t>(hist));
        // other lines now, or the ones kept have mostly slid off the top. A full
        // history only slides (its bins shift, above) and has no use for them.
        if (line_key != p_->mm_line_key || oldest < p_->mm_line_base || oldest - p_->mm_line_base > 4 * static_cast<std::uint64_t>(hist) + 4096 ||
            p_->mm_line_runs.size() > (1u << 18) || slid) {
            if (slid) { std::vector<Impl::MmLine>{}.swap(p_->mm_lines); std::vector<Impl::MmRun>{}.swap(p_->mm_line_runs); }
            p_->mm_lines.clear();
            p_->mm_line_runs.clear();
            p_->mm_line_base = oldest;
            p_->mm_line_key = line_key;
        }
    }
    // History line `l`, read once: its runs and how many of its cells show.
    const auto line_of = [&](std::int64_t l) -> const Impl::MmLine& {
        const std::size_t k = static_cast<std::size_t>(s.pushed_rows() - static_cast<std::uint64_t>(hist - l) - p_->mm_line_base);
        if (k >= p_->mm_lines.size()) p_->mm_lines.resize(k + 1);
        if (p_->mm_lines[k].n < 0) {
            const auto row = s.abs_row_cells(l);
            Impl::MmLine made{0, static_cast<std::uint32_t>(p_->mm_line_runs.size()), 0};
            int start = -1;
            std::uint32_t col = 0;
            const auto flush = [&](int end) {
                if (start >= 0) p_->mm_line_runs.push_back({static_cast<float>(start) / cols, static_cast<float>(end) / cols, col});
                start = -1;
            };
            for (int c = 0; c < static_cast<int>(row.size()); ++c) {
                const auto& cell = row[static_cast<std::size_t>(c)];
                if (cell.spacer() || cell.cp == U' ' || cell.cp == 0) { flush(c); continue; }
                ++made.n;
                const std::uint32_t fg = cell.pen.fg.is<toe::term::DefaultColor>() ? def : u32(pal.resolve(cell.pen.fg, true));
                if (start >= 0 && fg != col) flush(c);
                if (start < 0) { start = c; col = fg; }
            }
            flush(static_cast<int>(row.size()));
            made.count = static_cast<std::uint32_t>(p_->mm_line_runs.size()) - made.first;
            p_->mm_lines[k] = made;
        }
        return p_->mm_lines[k];
    };
    const auto name_of = [&](std::int64_t l0, std::int64_t l1) -> std::uint64_t {   // 0: a history row, or no token to go by
        if (l0 < hist || s.scroll_offset() != 0) return 0;
        std::uint64_t z = seed;
        for (std::int64_t l = l0; l < l1; ++l) {
            const std::uint64_t v = s.row_version(static_cast<std::int32_t>(l - hist));
            if (v == 0) return 0;
            z = mix(z + v * 0x9E3779B97F4A7C15ull);
        }
        return z | 1u;
    };
    std::ptrdiff_t moved = 0;   // where the last bin found was, from its place now (rows scroll together)
    const auto known = [&](std::size_t i, std::uint64_t name) -> const MinimapBin* {
        for (const std::ptrdiff_t by : {moved, std::ptrdiff_t{0}, std::ptrdiff_t{1}, std::ptrdiff_t{-1}}) {
            const std::ptrdiff_t k = static_cast<std::ptrdiff_t>(i) + by;
            if (k >= 0 && k < static_cast<std::ptrdiff_t>(old_bins.size()) && old_bins[static_cast<std::size_t>(k)].name == name) {
                moved = by;
                return &old_bins[static_cast<std::size_t>(k)];
            }
        }
        return nullptr;
    };
    for (int b = from; b < buckets; ++b) {
        if (b == mm_live_bucket_) mm_hist_runs_ = mm_.size();
        // the densest of up to three lines in the bucket stands for it
        const std::int64_t l0 = total * b / buckets, l1 = std::min(std::max(total * (b + 1) / buckets, l0 + 1), l0 + 3);
        const std::size_t runs0 = mm_.size();
        const std::uint64_t name = b >= mm_live_bucket_ ? name_of(l0, l1) : 0;
        if (name != 0) {
            if (const MinimapBin* was = known(mm_bins_.size(), name)) {
                for (std::uint32_t r = 0; r < was->count; ++r) {
                    mm_.push_back(old_tail[was->first + r]);
                    mm_.back().row = b;
                }
                mm_bins_.push_back({name, static_cast<std::uint32_t>(runs0 - mm_hist_runs_), was->count});
                continue;
            }
        }
        if (!slid && l1 <= hist && s.pushed_rows() >= static_cast<std::uint64_t>(hist)) {   // history all through: lines read before are not read again
            Impl::MmLine best_line = line_of(l0);
            for (std::int64_t l = l0 + 1; l < l1; ++l)
                if (const Impl::MmLine at = line_of(l); at.n > best_line.n) best_line = at;
            for (std::uint32_t r = 0; r < best_line.count; ++r) {
                const Impl::MmRun& run = p_->mm_line_runs[best_line.first + r];
                mm_.push_back({b, run.x0, run.x1, run.rgb});
            }
            if (b >= mm_live_bucket_)
                mm_bins_.push_back({name, static_cast<std::uint32_t>(runs0 - mm_hist_runs_), static_cast<std::uint32_t>(mm_.size() - runs0)});
            continue;
        }
        std::span<const toe::term::Cell> best;
        int best_n = -1;
        for (std::int64_t l = l0; l < l1; ++l) {
            const auto row = s.abs_row_cells(l);
            if (l1 - l0 == 1) { best = row; break; }   // the only one: nothing to compare
            int n = 0;
            for (const auto& cell : row) n += (!cell.spacer() && cell.cp != U' ' && cell.cp != 0) ? 1 : 0;
            if (n > best_n) { best_n = n; best = row; }
        }
        // coloured runs of non-blank cells
        int start = -1;
        std::uint32_t col = 0;
        const auto flush = [&](int end) {
            if (start >= 0) mm_.push_back({b, static_cast<float>(start) / cols, static_cast<float>(end) / cols, col});
            start = -1;
        };
        for (int c = 0; c < static_cast<int>(best.size()); ++c) {
            const auto& cell = best[static_cast<std::size_t>(c)];
            if (cell.spacer() || cell.cp == U' ' || cell.cp == 0) { flush(c); continue; }
            const auto& pen = cell.pen;
            const std::uint32_t fg = pen.fg.is<toe::term::DefaultColor>() ? def : u32(pal.resolve(pen.fg, true));
            if (start >= 0 && fg != col) flush(c);
            if (start < 0) { start = c; col = fg; }
        }
        flush(static_cast<int>(best.size()));
        if (b >= mm_live_bucket_)
            mm_bins_.push_back({name, static_cast<std::uint32_t>(runs0 - mm_hist_runs_), static_cast<std::uint32_t>(mm_.size() - runs0)});
    }
    if (mm_live_bucket_ >= buckets) mm_hist_runs_ = mm_.size();   // no live row sampled
    // the live tail drew the same runs as before (a keystroke on a row the
    // minimap doesn't sample): same version, so the bar's run layer is reused
    const bool same_tail = !slid && !grew && from > 0 && std::equal(mm_.begin() + static_cast<std::ptrdiff_t>(mm_hist_runs_), mm_.end(), old_tail.begin(), old_tail.end(),
                               [](const dsl::ScrollbackRun& a, const dsl::ScrollbackRun& b) {
                                   return a.row == b.row && a.x0 == b.x0 && a.x1 == b.x1 && a.rgb == b.rgb;
                               });
    if (!same_tail) ++mm_version_;
    return mm_;
}

Term::Map Term::minimap_shown(int buckets, bool held) const {
    if (!held || mm_buckets_ <= 0) {
        (void)minimap(buckets);
        const ScrollInfo at = scroll_info();
        mm_first_ = at.first; mm_total_ = at.total;
    }
    return {mm_, mm_buckets_, minimap_version(), mm_first_, mm_total_};
}

std::vector<dsl::ScrollbackRun> Term::minimap_afresh(int buckets) const {
    mm_.clear(); mm_bins_.clear();
    mm_key_ = mm_hist_key_ = mm_shape_key_ = 0;
    mm_hist_runs_ = 0; mm_live_bucket_ = 0;
    p_->mm_grow_key = 0; p_->mm_full_total = 0;
    p_->mm_line_key = 0;
    return minimap(buckets);
}

Term::Cursor Term::cursor() const {
    if (frame_held()) return {shown_cursor_.col, shown_cursor_.row, shown_cursor_.visible};   // mid-frame: where the last whole frame left it
    const auto& s = p_->m.screen;
    return {s.cursor().col.get(), s.cursor().row.get(), s.cursor_shown() && s.cursor_visible()};
}

// ── hints ──────────────────────────────────────────────────────────────────────────

std::vector<Term::Hint> Term::hints() const {
    using K = Hint::Kind;
    using Scan = std::size_t (*)(std::string_view, std::size_t);
    const auto& s = p_->m.screen;
    std::vector<Hint> out;
    std::string line;
    struct At { std::int64_t row; int col; };
    std::vector<At> at;
    std::vector<std::pair<std::size_t, std::size_t>> taken;
    const std::int64_t top = s.viewport_to_abs(0), end = top + s.size().rows;
    constexpr std::int64_t kBeyond = 16;   // rows of a line read past the view's edges
    for (std::int64_t next = end - 1; next >= top;) {
        // the line on this row, over all the rows it wraps into, as text, with each byte's cell
        std::int64_t first = next, last = next;
        while (first > top - kBeyond && s.wrapped_abs(first - 1)) --first;
        while (last < end + kBeyond && s.wrapped_abs(last)) ++last;
        next = first - 1;
        line.clear();
        at.clear();
        for (std::int64_t r = first; r <= last; ++r) {
            const auto cells = s.abs_row_cells(r);
            for (int c = 0; c < static_cast<int>(cells.size()); ++c) {
                const auto& cell = cells[static_cast<std::size_t>(c)];
                if (cell.spacer()) continue;
                put_utf8(line, cell.cp == 0 ? U' ' : cell.cp);
                at.resize(line.size(), At{r, c});
            }
        }
        taken.clear();
        const auto add = [&](Scan scan, K kind) {
            for (std::size_t i = 0; i < line.size();) {
                std::size_t b = i, e = scan(line, i);
                if (e == hint_scan::npos || e <= b) { ++i; continue; }
                i = e;
                while (e > b && std::string_view{".,;:)]}'\""}.find(line[e - 1]) != std::string_view::npos) --e;
                if (e - b < 3) continue;
                bool clash = false;
                for (auto [tb, te] : taken) clash = clash || (b < te && e > tb);
                if (clash) continue;
                std::string text = line.substr(b, e - b);
                if (kind == K::hash) {   // a hash has digits and letters
                    bool dig = false, let = false;
                    for (char ch : text) {
                        dig = dig || (ch >= '0' && ch <= '9');
                        let = let || (ch >= 'a' && ch <= 'f');
                    }
                    if (!dig || !let) continue;
                }
                if (kind == K::path && text.find('/') == std::string::npos) continue;
                taken.push_back({b, e});
                while (b < e && at[b].row < top) ++b;   // (begun above the view: labelled where it comes into it)
                if (b == e || at[b].row >= end) continue;
                std::size_t z = b;
                while (z + 1 < e && at[z + 1].row == at[b].row) ++z;
                out.push_back({kind, static_cast<int>(at[b].row - top), at[b].col, at[z].col + 1 - at[b].col, std::move(text)});
            }
        };
        add(hint_scan::scan_url, K::url);
        add(hint_scan::scan_ip, K::ip);
        add(hint_scan::scan_path, K::path);
        add(hint_scan::scan_hash, K::hash);
    }
    return out;
}

// ── snapshot ───────────────────────────────────────────────────────────────

bool Term::app_cursor_shape() const { return p_->m.screen.cursor_style() != Screen::CursorStyle{}; }

std::int64_t Term::total_rows() const { return p_->m.screen.total_rows(); }
std::int64_t Term::cursor_abs() const {
    const auto& s = p_->m.screen;
    return static_cast<std::int64_t>(s.history_rows()) + s.cursor().row.get();
}

std::int64_t Term::live_bottom_abs() const {
    // The lowest row with anything on it (a glyph, or a colour of its own),
    // or the cursor's when that is lower: a shell's prompt is the last line;
    // an inline TUI's status bar sits under its input box, where the cursor
    // is, and moves only when the UI's height does.
    const auto& s = p_->m.screen;
    const std::int64_t top = static_cast<std::int64_t>(s.history_rows());
    const std::int64_t low = cursor_abs();
    for (int r = s.size().rows - 1; r >= 0 && top + r > low; --r)
        for (const auto& c : s.abs_row_cells(top + r))
            if ((c.cp != 0 && c.cp != U' ') || !c.pen.bg.is<toe::term::DefaultColor>()) return top + r;
    return low;
}

dsl::TermGrid Term::grid_at(std::int64_t first_abs, int rows, int max_cols) const {
    const auto& s = p_->m.screen;
    const auto& pal = s.palette();
    dsl::TermGrid g;
    g.cols = max_cols > 0 ? std::min(max_cols, s.size().cols) : s.size().cols;
    g.rows = std::max(rows, 0);
    g.cursor_visible = false;
    g.lines.resize(static_cast<std::size_t>(g.rows));
    for (int r = 0; r < g.rows; ++r) {
        auto& out = g.lines[static_cast<std::size_t>(r)].cells;
        out.resize(static_cast<std::size_t>(g.cols));
        const auto cells = s.abs_row_cells(first_abs + r);
        for (int c = 0; c < g.cols && c < static_cast<int>(cells.size()); ++c)
            convert_cell(s, pal, cells[static_cast<std::size_t>(c)], out[static_cast<std::size_t>(c)], bold_bright_);
    }
    // prompt marks in the peek too -- their rows are the NORMAL screen's; the
    // alternate screen (vim, htop, cmatrix) has its own rows and no prompts
    if (!s.on_alt_screen()) for (const auto& b : p_->m.commands.blocks()) {
        if (!block_valid(b)) continue;
        const std::int64_t vr = b.prompt_row - first_abs;
        if (b.prompt_row < 0 || vr < 0 || vr >= g.rows) continue;
        g.lines[static_cast<std::size_t>(vr)].mark = b.output_row < 0 ? dsl::TermMark::prompt
                                                     : !b.finished()  ? dsl::TermMark::running
                                                     : b.succeeded()  ? dsl::TermMark::ok
                                                                      : dsl::TermMark::error;
    }
    return g;
}

void Term::set_scroll_offset(int offset) {
    auto& s = p_->m.screen;
    offset = std::clamp(offset, 0, s.history_rows());
    if (offset == s.scroll_offset()) return;
    s.scroll(offset - s.scroll_offset());
    ++epoch_;
}

std::optional<Term::Command> Term::command_at_top() const {
    const auto& s = p_->m.screen;
    if (s.on_alt_screen()) return std::nullopt;
    const std::int64_t top = s.viewport_to_abs(0);
    for (const auto& c : commands()) {
        if (!c.ran || c.prompt_row < 0 || c.prompt_row >= top) continue;
        const std::int64_t end = c.finished && c.end_row >= 0 ? c.end_row : s.total_rows();
        if (top < end) return c;
    }
    return std::nullopt;
}

dsl::TermGrid Term::snapshot(bool above, dsl::TermGrid* reuse) const {
    using toe::term::Attr;
    using toe::term::has;
    auto& s = p_->m.screen;   // `above` peeks one row up by scrolling and back: state is restored
    const auto& pal = s.palette();
    above = above && s.scroll_offset() < s.history_rows();
    const int shift = above ? 1 : 0;
    dsl::TermGrid g;
    g.cols = s.size().cols;
    g.rows = s.size().rows + shift;
    g.lines.resize(static_cast<std::size_t>(g.rows));
    const bool searching = s.searching(), selecting = s.has_selection();
    if (reuse != nullptr && reuse->cols != g.cols) reuse = nullptr;
    // Where a row of this grid was in `reuse`: as far off as the last one
    // found (rows scroll together), else in its own place, else wherever its
    // token is: several lines of output between two frames, or one while the
    // row above was being peeked at, moved every row by more than one, and a
    // grid of rows it already had was built again from the cells.
    int moved = 0;
    std::vector<std::pair<std::uint64_t, int>> by_version;
    bool indexed = false;
    const auto take = [&](int r, std::uint64_t version) -> dsl::TermRowView* {
        if (reuse == nullptr || version == 0) return nullptr;
        const int n = static_cast<int>(reuse->lines.size());
        const auto is = [&](int k) {
            return k >= 0 && k < n && reuse->lines[static_cast<std::size_t>(k)].version == version &&
                   static_cast<int>(reuse->lines[static_cast<std::size_t>(k)].cells.size()) == g.cols;
        };
        for (const int k : {r + moved, r, r + 1, r - 1})
            if (is(k)) { moved = k - r; return &reuse->lines[static_cast<std::size_t>(k)]; }
        if (!indexed) {
            indexed = true;
            by_version.reserve(static_cast<std::size_t>(n));
            for (int k = 0; k < n; ++k)
                if (const std::uint64_t v = reuse->lines[static_cast<std::size_t>(k)].version; v != 0) by_version.emplace_back(v, k);
            std::ranges::sort(by_version);
        }
        const auto it = std::ranges::lower_bound(by_version, std::pair<std::uint64_t, int>{version, 0});
        if (it != by_version.end() && it->first == version && is(it->second)) {
            moved = it->second - r;
            return &reuse->lines[static_cast<std::size_t>(it->second)];
        }
        return nullptr;
    };
    const auto emit = [&](int vrow, int r) {
        const auto cells = s.row(toe::Row{vrow});
        dsl::TermRowView& line = g.lines[static_cast<std::size_t>(r)];
        const std::int64_t abs = s.viewport_to_abs(vrow);
        // toe's row_version names a live row's CONTENT (equal tokens, equal
        // cells; a row that scrolls carries its token up -- toe's
        // damage_test proves both), so the view keys this row on it instead
        // of hashing every cell, and a line of output under a full screen
        // rebuilds one row, not all of them. Cells also depend on the
        // palette, and tokens only mean something within one Term.
        // Scrolled back, a history row is named by where it is and
        // history_epoch (which moves with any change to history), so a glide
        // through it hashes nothing; a live row seen from history has no
        // version (0): hashed.
        std::uint64_t v = s.row_version(vrow), at = 0;
        if (v == 0 && abs >= 0 && abs < s.history_rows()) { v = s.history_epoch() | (1ull << 63); at = static_cast<std::uint64_t>(abs) + 1; }
        if (v != 0) {
            // each input folded in on its own: XORed together, two different
            // (token, palette) pairs could name one row (a reset moves both)
            const auto mix = [](std::uint64_t z) { z = (z ^ (z >> 31)) * 0x7FB5D329728EA185ull; return z ^ (z >> 27); };
            std::uint64_t z = mix(v ^ id_);
            z = mix(z + palette_epoch_ * 0x9E3779B97F4A7C15ull);
            z = mix(z + s.palette_epoch() * 0xBF58476D1CE4E5B9ull);
            z = mix(z + at * 0x94D049BB133111EBull);
            z = mix(z + p_->gen * 0xC2B2AE3D27D4EB4Full);
            line.version = z | 1u;
        }
        if (dsl::TermRowView* was = take(r, line.version)) {
            line.cells = std::move(was->cells);
            line.blinks = was->blinks;
            was->version = 0;   // given away
        } else {
            line.cells.resize(static_cast<std::size_t>(g.cols));
            const int n = std::min(g.cols, static_cast<int>(cells.size()));
            for (int c = 0; c < n; ++c) {
                dsl::TermCell& d = line.cells[static_cast<std::size_t>(c)];
                convert_cell(s, pal, cells[static_cast<std::size_t>(c)], d, bold_bright_);
                if ((d.flags & dsl::term_attr::blink) != 0 && !d.text.empty() && d.text != " ") line.blinks = true;
            }
        }
        if (!selecting && !searching) return;
        // selection and search matches, as runs on this row
        int sel_start = -1;
        for (int c = 0; selecting && c < g.cols; ++c) {
            const bool in_sel = s.is_selected(abs, c);
            if (in_sel && sel_start < 0) sel_start = c;
            if (!in_sel && sel_start >= 0) {
                g.selection.push_back({r, sel_start, c - sel_start});
                sel_start = -1;
            }
        }
        if (sel_start >= 0) g.selection.push_back({r, sel_start, g.cols - sel_start});
        if (!searching) return;
        for (const auto& mt : s.search_matches_on(abs)) {   // side by side: one run, but for the current one
            const int n = static_cast<int>(g.matches.size());
            const bool current = s.is_current_search_match(abs, mt.start.col);
            if (current) g.current_match = n;
            else if (n > 0 && g.current_match != n - 1 && g.matches.back().row == r && g.matches.back().col + g.matches.back().len == mt.start.col) {
                g.matches.back().len += mt.len;
                continue;
            }
            g.matches.push_back({r, mt.start.col, mt.len});
        }
    };
    if (above) { s.scroll(1); emit(0, 0); s.scroll(-1); }
    for (int r = 0; r < s.size().rows; ++r) emit(r, r + shift);
    blinks_ = std::ranges::any_of(g.lines, [](const dsl::TermRowView& l) { return l.blinks; });
    g.hover_link = s.hover_link();
    // shell-integration marks on prompt rows (never on the alternate screen:
    // command rows are the normal screen's history, not the full-screen app's grid)
    if (!s.on_alt_screen()) for (const auto& b : p_->m.commands.blocks()) {
        if (!block_valid(b)) continue;
        if (b.prompt_row < 0) continue;
        const std::int64_t vr = b.prompt_row - s.viewport_to_abs(0) + shift;
        if (vr < 0 || vr >= g.rows) continue;
        g.lines[static_cast<std::size_t>(vr)].mark =
            b.output_row < 0 ? dsl::TermMark::prompt
            : !b.finished()  ? dsl::TermMark::running
            : b.succeeded()  ? dsl::TermMark::ok : dsl::TermMark::error;
    }
    const auto cur = s.cursor();
    g.cursor_row = cur.row.get() + shift;
    g.cursor_col = cur.col.get();
    g.cursor_visible = s.cursor_shown() && s.cursor_visible();
    switch (s.cursor_style().shape) {
        case Screen::CursorShape::bar: g.cursor_shape = dsl::TermCursorShape::beam; break;
        case Screen::CursorShape::underline: g.cursor_shape = dsl::TermCursorShape::underscore; break;
        default: g.cursor_shape = dsl::TermCursorShape::block; break;
    }
    return g;
}

// ── inline pictures ──

std::vector<Term::Picture> Term::pictures() const {
    const auto& s = p_->m.screen;
    const auto& gfx = s.graphics();
    std::vector<Picture> out;
    if (gfx.empty()) return out;
    for (const auto& d : s.picture_draws()) {
        const auto* img = gfx.image_by_key(d.image);
        if (img == nullptr || img->width <= 0 || img->height <= 0 || d.width <= 0 || d.height <= 0) continue;
        Picture pic;
        pic.image = d.image;
        pic.row = d.row;
        pic.col = d.col;
        pic.x = d.x;
        pic.y = d.y;
        pic.width = d.width;
        pic.height = d.height;
        pic.src_x = d.src_x; pic.src_y = d.src_y; pic.src_w = d.src_w; pic.src_h = d.src_h;
        pic.img_w = img->width;
        pic.img_h = img->height;
        pic.layer = d.layer == toe::term::PictureDraw::Layer::under_backgrounds ? 0
                  : d.layer == toe::term::PictureDraw::Layer::under_text      ? 1 : 2;
        out.push_back(pic);
    }
    return out;
}

std::vector<std::pair<std::uint64_t, std::uint64_t>> Term::placed_images() const {
    const auto& gfx = p_->m.screen.graphics();
    std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
    for (const auto& p : gfx.placements()) {
        const auto* img = gfx.image_by_key(p.image);
        if (img == nullptr || img->rgba.empty()) continue;
        if (std::ranges::find(out, p.image, &std::pair<std::uint64_t, std::uint64_t>::first) == out.end())
            out.emplace_back(p.image, img->version);
    }
    return out;
}

const std::vector<std::uint8_t>* Term::picture_pixels(std::uint64_t key, int& w, int& h) const {
    const auto* img = p_->m.screen.graphics().image_by_key(key);
    if (img == nullptr || img->rgba.size() != static_cast<std::size_t>(img->width) * static_cast<std::size_t>(img->height) * 4) return nullptr;
    w = img->width;
    h = img->height;
    return &img->rgba;
}

void Term::sync_picture_colors() {
    auto& s = p_->m.screen;
    if (!s.graphics().has_images()) return;
    const auto& pal = s.palette();
    std::array<toe::Rgb, 256> c{};
    for (int i = 0; i < 248; ++i) c[static_cast<std::size_t>(i)] = pal.by_index(static_cast<std::uint8_t>(i));
    c[248] = pal.default_bg();
    c[249] = pal.default_fg();
    c[250] = pal.dynamic(17);   // selection (xterm's highlight) bg
    c[251] = pal.dynamic(19);   // and fg
    c[252] = pal.cursor_color();
    c[253] = pal.default_bg();  // the cursor's text
    c[254] = pal.default_fg();  // links
    c[255] = pal.default_fg();
    (void)s.set_picture_colors(c);
}

std::uint64_t Term::pictures_revision() const noexcept { return p_->m.screen.graphics().revision(); }

void Term::set_cell_pixels(int w, int h) { p_->m.screen.set_cell_size(std::max(w, 1), std::max(h, 1)); }

bool Term::tick_pictures(std::uint64_t now_ms) {
    if (!p_->m.screen.tick_animations(now_ms)) return false;
    ++epoch_;
    return true;
}

std::uint64_t Term::next_picture_frame() const noexcept { return p_->m.screen.next_animation_deadline(); }

}  // namespace hand

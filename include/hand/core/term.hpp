#pragma once
// hand::Term — toe's terminal model, plus what a host needs around it.
//
//   bytes from the pty ──feed()──▶ toe::term::Model ──snapshot()──▶ mayag TermGrid
//   keys / text / paste ──encode──▶ bytes for the pty
//
// toe owns every VT semantic (parser, screen, scrollback, selection, modes).
// This file only translates between toe's types and mayag's widget types.
// Kept out of the app header so editing the view never recompiles toe glue.

#include <hand/core/clip.hpp>
#include <hand/core/palette.hpp>

#include <mayag/core/event.hpp>
#include <mayag/widget/scrollback_bar.hpp>
#include <mayag/widget/terminal_view.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hand {

/// A desktop notification the program asked for (OSC 9, OSC 777, OSC 99).
struct Note {
    std::string title, body;
    std::string id;   ///< OSC 99 i=: replaces an earlier one with the same id ("": never)
    enum class When : std::uint8_t { always, unfocused, invisible };
    When when = When::always;   ///< show it only when the tab lacks focus / is not visible
    int  urgency = 1;           ///< 0 low, 1 normal, 2 critical
    bool close = false;         ///< close notification `id` instead
    int  expire_ms = -1;        ///< -1 the daemon's policy, 0 never
};
/// The program's progress (OSC 9;4), for the tab's ring.
struct Progress {
    enum class State : std::uint8_t { none, normal, error, indeterminate, paused };
    State state = State::none;
    int   percent = 0;
};

/// What the host must do after feeding output.
struct Effects {
    std::string reply;          ///< bytes to write back to the pty (query answers)
    std::string title;          ///< new window title, if set
    bool        title_set = false;
    std::string clipboard;      ///< OSC 52 copy
    bool        clipboard_set = false;
    bool        bell = false;
    std::vector<Note> notes;    ///< notifications to show
    std::optional<Progress> progress;   ///< set: the program's progress changed
    std::vector<ClipAsk> clip_asks;     ///< the program asks for the clipboard (OSC 52 ?, OSC 5522 read)
    std::vector<ClipPut> clip_puts;     ///< ...or puts several types on it (OSC 5522 write)
};

class Term {
  public:
    /// `entropy` seeds the DEC 2034 tokens (toe never reads the OS).
    Term(int cols, int rows, const Palette& pal, int scrollback = 10000, std::uint64_t entropy = 0);
    ~Term();
    Term(Term&&) noexcept;
    Term& operator=(Term&&) noexcept;

    [[nodiscard]] int cols() const;
    [[nodiscard]] int rows() const;

    /// Fold pty output into the model.
    /// Fold output in. `now_ms`: when it arrived on the wall clock (unix
    /// ms), the time OSC 133 command blocks are stamped with.
    Effects feed(std::string_view bytes, std::int64_t now_ms = 0);
    /// The screen, its history and modes as a toe pack (a THP checkpoint).
    [[nodiscard]] std::string pack() const;
    /// How many of the last bytes fed are of a sequence or a character that is
    /// not whole yet: a pack is the screen as it was before them.
    [[nodiscard]] std::uint64_t unfinished() const noexcept;
    /// Become the screen a pack holds (a keeper's snapshot). False: damaged
    /// (what was read before the damage stays).
    bool unpack(std::string_view packed);
    /// The grid a pack was made at, from its head alone ({0, 0}: not a pack):
    /// what to check before unpacking one from another machine (unpack sizes
    /// the screen to it while it loads).
    [[nodiscard]] static std::pair<int, int> pack_size(std::string_view packed) noexcept;
    void resize(int cols, int rows);
    /// For a pty that repaints its viewport after a resize (ConPTY): a
    /// drag reshapes the grid every frame, but the pty only hears the final
    /// size. Lines the drag pushed into history are still in the PTY's
    /// viewport, and its repaint would paint them on screen a second time.
    /// So the model is kept as it was when the pty last heard a size
    /// (mark_pty_sized), and the size the pty is about to hear is reached
    /// from THAT in one step (resize_for_pty): every line exactly once.
    void mark_pty_sized();
    void resize_for_pty(int cols, int rows);
    void drop_pty_sized() noexcept;
    /// Cells moved by re-wraps so far (history + screen, per resize): the
    /// cost a caller must keep out of interactive frames.
    [[nodiscard]] std::uint64_t reflowed_cells() const noexcept { return reflowed_cells_; }
    /// Swap the colour scheme live (the app's OSC 4/10/11... give way to it).
    /// Returns what the program is owed for it: the DSR 997 light/dark notice
    /// when it asked (mode 2031) and the scheme changed sides; else empty.
    [[nodiscard]] std::string set_palette(const Palette& p);
    /// What the program running here set over the scheme: OSC 10 / 11 / 12 /
    /// 17 / 19 (text, paper, cursor, selection), and DECSCNM (?5, the screen
    /// in reverse). The view draws them; a scheme change clears them.
    struct Overrides {
        std::optional<std::uint32_t> fg, bg, cursor, selection, selection_fg;
        bool reverse = false;
        [[nodiscard]] bool any() const noexcept { return fg || bg || cursor || selection || selection_fg || reverse; }
    };
    [[nodiscard]] Overrides overrides() const;
        /// Bold text in the 8 ANSI colours takes their bright twins (xterm's
    /// boldColors); off: bold changes only the weight.
    void set_bold_is_bright(bool on);
    /// Change scrollback capacity (drops history beyond it).
    void set_scrollback(int lines);
    /// Crop (don't rewrap) the prompt on resize -- for shells that repaint by counting rows.
    void set_prompt_protect(bool on);

    // ── input → bytes for the pty ──────────────────────────────────────
    /// A named key (arrows, enter, F-keys, ctrl-letters...). Empty when the
    /// key produces nothing (pure modifiers).
    [[nodiscard]] std::string encode_key(mayag::Key key, mayag::Mods mods) const;
    /// A whole key press, as the program asked to hear keys (the kitty
    /// keyboard protocol's flags, else legacy): where it sits, its
    /// characters, the text it types. Empty when its TextEvent types it.
    [[nodiscard]] std::string encode_key(const mayag::KeyEvent& key) const;
    /// A key let go: CSI ... :3 u when the program asked for releases.
    [[nodiscard]] std::string encode_key_up(const mayag::KeyUpEvent& key) const;
    /// The kitty keyboard protocol flags the program set (0: legacy).
    [[nodiscard]] int kitty_flags() const;
    /// Committed text (typing, IME).
    [[nodiscard]] std::string encode_text(std::string_view utf8, mayag::Mods mods) const;
    /// A paste, bracketed when the app asked for it.
    [[nodiscard]] std::string encode_paste(std::string_view utf8) const;
    /// Focus in/out report (DEC 1004), or "" when not requested.
    [[nodiscard]] std::string encode_focus(bool focused) const;

    // ── mouse ──────────────────────────────────────────────────────────
    /// Does the running app want the mouse (vim, htop, tmux)? Shift bypasses.
    [[nodiscard]] bool mouse_reporting() const;
    /// ...passively (DECSET 2029, zero): it gets clicks and motion, but the
    /// wheel scrolls hand's scrollback and a drag selects, as with no app.
    [[nodiscard]] bool mouse_passive() const;
    /// ...and every pointer move, button or not (DECSET 1003): hover in TUIs.
    [[nodiscard]] bool mouse_any_motion() const;
    /// The pointer shape the program asked for (OSC 22, kitty's spec), on
    /// the screen in front; nullopt: the terminal's own.
    [[nodiscard]] std::optional<mayag::CursorShape> pointer_shape() const;
    /// SGR/X10 mouse report for a button press(0..2)/release/motion/wheel(64/65).
    /// `handled`: hand acted on it itself (passive tracking's fourth field).
    [[nodiscard]] std::string encode_mouse(int button, int col, int row, bool press, bool motion, mayag::Mods mods,
                                           bool handled = false) const;

    // ── scrollback + selection ─────────────────────────────────────────
    void scroll(int lines);   ///< +up into history, -down
    void scroll_to_bottom();
    [[nodiscard]] bool alt_screen() const;
    /// The app is mid-frame under DEC 2026 synchronized output (it sent
    /// ?2026h and not yet ?2026l): what the screen holds is half drawn.
    [[nodiscard]] bool frame_open() const;
    /// Show the last WHOLE frame, not this one: a synchronized frame is open
    /// and has not overstayed (let_frame_show). A multiplexer's bar redraw, an
    /// inline TUI's repaint: drawn mid-way they tear (a bar half erased, the
    /// cursor on the bar, rows half rewritten); kitty, foot and Ghostty hold.
    [[nodiscard]] bool frame_held() const { return frame_open() && !frame_late_; }
    /// The frame has been open too long (a program that died mid-frame, or
    /// forgot ?2026l): draw what is there until it closes.
    void let_frame_show() noexcept { if (!frame_late_) { frame_late_ = true; ++epoch_; } }
    /// Frames opened so far: a timer armed for one open frame knows its own.
    [[nodiscard]] std::uint64_t frames_opened() const noexcept { return frames_opened_; }
    /// Does a line feed at the bottom move the whole screen? False under a
    /// DECSTBM region narrower than the screen (a TUI's or a multiplexer's bar
    /// stays put below or above it).
    [[nodiscard]] bool scrolls_whole_screen() const;
    [[nodiscard]] int  scroll_offset() const;
    [[nodiscard]] int  history() const;
    void select_begin(int col, int row, int clicks, bool block = false);   ///< viewport coords; 2 = word, 3 = line
    /// Select absolute (r0,c0)..(r1,c1); mode 0 characters, 1 whole lines, 2 a block.
    void select_abs(std::int64_t r0, int c0, std::int64_t r1, int c1, int mode);
    struct SelInfo {
        bool any = false, block = false, lines_mode = false;
        std::int64_t r0 = 0, r1 = 0;   ///< absolute rows, inclusive
        int c0 = 0, c1 = 0;
        int lines = 0;
        std::size_t chars = 0;         ///< codepoints in the copied text
    };
    [[nodiscard]] SelInfo selection_info() const;
    [[nodiscard]] std::int64_t view_to_abs(int row) const;
    /// One absolute row as one codepoint per column (U' ' for blank, 0 for a wide glyph's spacer).
    [[nodiscard]] std::u32string line(std::int64_t abs) const;
    /// Does absolute row `abs` soft-wrap into the next (one logical line continues)?
    [[nodiscard]] bool wrapped(std::int64_t abs) const;
    [[nodiscard]] bool bracketed() const;   ///< the app asked for bracketed paste
    [[nodiscard]] bool paste_events() const;   ///< ...or paste events (DECSET 5522): the clipboard's types, not its text
    void select_extend(int col, int row);
    /// A character selection between two cell EDGES (0..cols), as kitty and
    /// every text field select: a press that hasn't crossed an edge selects
    /// nothing; dragging into a cell's far half takes that cell. Rows absolute.
    void select_edges(std::int64_t anchor_row, int anchor_edge, std::int64_t head_row, int head_edge);
    void select_clear();
    [[nodiscard]] bool has_selection() const;
    [[nodiscard]] std::string selection_text() const;

    // ── links ───────────────────────────────────────────────────────────────
    /// The link under a cell: an OSC 8 hyperlink, else a URL in the text.
    [[nodiscard]] std::string link_at(int col, int row) const;
    /// Underline the OSC 8 link under a cell (-1,-1 clears). True if it changed.
    bool hover(int col, int row);

    // ── search ─────────────────────────────────────────────────────────────
    /// Search scrollback + screen; returns the match count (smart case).
    std::size_t search(std::string_view query);
    void search_next();
    void search_prev();
    void search_clear();
    [[nodiscard]] std::size_t search_count() const;
    [[nodiscard]] std::size_t search_current() const;   ///< 1-based, 0 = none
    /// The absolute rows with a search match, each once, and the current
    /// match's (-1: none) -- for the minimap.
    [[nodiscard]] std::vector<std::int64_t> search_rows() const;
    [[nodiscard]] std::int64_t search_current_row() const;
    /// Rows a full scrollback (or a clear) dropped off its top so far: an
    /// absolute row kept from before is that much further up now.
    [[nodiscard]] std::uint64_t trimmed_rows() const noexcept;

    // ── shell integration (OSC 133 / 7) ───────────────────────────────────────
    struct Command {
        std::uint64_t id = 0;
        std::int64_t  prompt_row = -1, output_row = -1, end_row = -1;   ///< absolute
        bool          ran = false;       ///< a command was entered (C seen)
        bool          finished = false;
        int           exit_code = 0;
        std::int64_t  duration_ms = 0;
        std::int64_t  start_ms = 0;      ///< wall clock (ms since epoch) when output began; 0 = unknown
        std::string   cwd;               ///< OSC 7 directory at its prompt, as a path ("" = unknown)
    };
    [[nodiscard]] const std::vector<Command>& commands() const;
    /// Commands that finished with an id above `after`, oldest first: what a
    /// notification scan needs. Walks back from the newest block and stops at
    /// `after` -- O(new commands), where commands() copies every block (and
    /// decodes every cwd) on every chunk of output.
    [[nodiscard]] std::vector<Command> finished_since(std::uint64_t after) const;
    [[nodiscard]] std::string command_text(const Command& c) const;   ///< the typed line
    [[nodiscard]] std::string output_text(const Command& c) const;
    /// Scroll to the previous (-1) / next (+1) prompt. False when there is none.
    bool jump_prompt(int dir);
    [[nodiscard]] std::string cwd() const;   ///< OSC 7, as a path ("" if unknown)
    /// ...and the machine OSC 7 named ("file://box/x": "box"; "" when it
    /// named none, or no OSC 7 came): an ssh tab's shell says it is elsewhere.
    [[nodiscard]] std::string cwd_host() const;

    // ── the scrollback as a whole (minimap) ──────────────────────────────────
    struct ScrollInfo { int total = 0, first = 0, visible = 0; };   ///< in absolute rows
    [[nodiscard]] ScrollInfo scroll_info() const;
    /// The scrollback binned into `buckets` minimap rows: one sampled line per
    /// bucket, as coloured runs (cached until the content changes).
    [[nodiscard]] const std::vector<mayag::dsl::ScrollbackRun>& minimap(int buckets) const;
    /// The same, from nothing it kept (tests: what it kept must give this).
    [[nodiscard]] std::vector<mayag::dsl::ScrollbackRun> minimap_afresh(int buckets) const;
    /// Identifies what the last minimap() returned (changes with it).
    [[nodiscard]] std::uint64_t minimap_version() const noexcept { return ((mm_version_ << 1) | 1u) ^ (id_ << 1); }
    /// The minimap as a window shows it: minimap(buckets) -- or, `held`, what
    /// the last minimap() returned, whatever the screen holds since (nothing
    /// is read: the app holds it while output streams, and says when it is
    /// due again). `buckets` is what those runs were binned into; `first`
    /// and `total` are scroll_info()'s as the last call not held saw them
    /// (the rows a map lights as in view).
    struct Map { std::span<const mayag::dsl::ScrollbackRun> runs; int buckets = 0; std::uint64_t version = 0; int first = 0, total = 0; };
    [[nodiscard]] Map minimap_shown(int buckets, bool held) const;

    // ── cursor (viewport cell; visible = false when off screen / hidden) ──
    struct Cursor { int col = 0, row = 0; bool visible = false; };
    [[nodiscard]] Cursor cursor() const;

    // ── hints: the actionable things on screen ─────────────────────────────
    struct Hint {
        enum class Kind : std::uint8_t { url, path, hash, ip, number } kind = Kind::url;
        int row = 0, col = 0, len = 0;   ///< viewport cells
        std::string text;
    };
    /// URLs, paths, git hashes, IPs on the visible screen (bottom line first),
    /// whole when they wrap: row, col and len are the part on their first row in view.
    [[nodiscard]] std::vector<Hint> hints() const;

    /// The visible screen as mayag's TermGrid. `above`: also the row just
    /// above the viewport, as line 0 (for sub-row smooth scrolling); every
    /// row index in the grid is then +1.
    /// `reuse`: an earlier snapshot of this Term, done with: rows whose
    /// version is unchanged are MOVED out of it instead of converted again
    /// (a keystroke converts one row, a scrolled line one). Same result.
    [[nodiscard]] mayag::dsl::TermGrid snapshot(bool above = false, mayag::dsl::TermGrid* reuse = nullptr) const;
    /// Any absolute rows as a grid (a peek / live tail), at most `max_cols` wide.
    [[nodiscard]] mayag::dsl::TermGrid grid_at(std::int64_t first_abs, int rows, int max_cols = 0) const;
    [[nodiscard]] std::int64_t total_rows() const;
    [[nodiscard]] std::int64_t cursor_abs() const;   ///< the live cursor's absolute row
    /// The bottom of what the live screen shows: the lowest non-blank row,
    /// or the cursor's if lower (where a live tail ends).
    [[nodiscard]] std::int64_t live_bottom_abs() const;
    /// Set the scrollback position directly (0 = live, history() = top).
    void set_scroll_offset(int offset);
    /// The command whose OUTPUT is at the top of the view, with its prompt
    /// scrolled away (the sticky header), if any.
    [[nodiscard]] std::optional<Command> command_at_top() const;
    /// Has the running app chosen a cursor shape (DECSCUSR)? Else the config's applies.
    [[nodiscard]] bool app_cursor_shape() const;
    /// Bumps on every change that affects snapshot(); for caching.
    [[nodiscard]] std::uint64_t epoch() const noexcept { return epoch_; }
    /// The last snapshot() showed SGR 5/6 blinking text: the app runs the
    /// text blink's clock while it does.
    [[nodiscard]] bool blinks() const noexcept { return blinks_; }

    // ── inline pictures (kitty graphics, sixel, iTerm2) ──
    /// Where one picture (or a run of Unicode placeholder cells) is drawn.
    struct Picture {
        std::uint64_t image = 0;     ///< toe's image key
        int row = 0, col = 0;        ///< the cell the offsets count from, in view rows (< 0: above the top)
        int x = 0, y = 0;            ///< device px from that cell's top-left
        int width = 0, height = 0;   ///< device px drawn
        float src_x = 0, src_y = 0, src_w = 0, src_h = 0;   ///< the part of the image shown (its pixels)
        int img_w = 0, img_h = 0;    ///< the image's pixels
        /// 0 under the cell backgrounds, 1 over them and under the text, 2 over the text
        int layer = 2;
    };
    /// The pictures in view, in draw order.
    [[nodiscard]] std::vector<Picture> pictures() const;
    /// Every image a placement shows and its pixels' version (a texture keys on both).
    [[nodiscard]] std::vector<std::pair<std::uint64_t, std::uint64_t>> placed_images() const;
    /// What image `key` shows now (RGBA8, top-down), or null.
    [[nodiscard]] const std::vector<std::uint8_t>* picture_pixels(std::uint64_t key, int& w, int& h) const;
    /// Palette-indexed pictures (kitty f=8/16) take the palette's colours.
    void sync_picture_colors();
    /// Bumps whenever an image or a placement changes.
    [[nodiscard]] std::uint64_t pictures_revision() const noexcept;
    /// The cell in device pixels: how many cells a picture of n pixels covers,
    /// and what CSI 14/16 t report.
    void set_cell_pixels(int w, int h);
    /// Advance animated pictures to wall-clock `now_ms`; true if a frame changed.
    bool tick_pictures(std::uint64_t now_ms);
    /// When the next animation frame is due (wall-clock ms), or 0.
    [[nodiscard]] std::uint64_t next_picture_frame() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> p_;
    std::unique_ptr<Impl> pty_sized_;   ///< the model when the pty last heard a size (pty repaints on resize)
    std::string           out_since_mark_;   ///< output fed since pty_sized_ (replayed onto it)
    bool                  pty_repaints_ = false;
    mutable std::vector<mayag::dsl::ScrollbackRun> mm_;
    mutable std::uint64_t mm_key_ = 0;
    mutable int           mm_buckets_ = 0;   ///< what mm_ was binned into (0: nothing yet)
    mutable int           mm_first_ = 0, mm_total_ = 0;   ///< see Map
    mutable bool          blinks_ = false;   ///< see blinks()
    std::uint64_t         epoch_ = 1;
    std::uint64_t         content_epoch_ = 1;   ///< output / resize / palette only (not scrolling)
    std::uint64_t         reflowed_cells_ = 0;  ///< see reflowed_cells()
    std::uint64_t         palette_epoch_ = 1;   ///< set_palette()s
    bool                  bold_bright_ = true;  ///< set_bold_is_bright
    std::uint64_t         id_ = 0;              ///< tells this Term's row versions from another's
    // DEC 2026: the cursor as the last whole frame left it (cursor() while a
    // frame is held), whether the open frame overstayed, and a count of opens
    struct ShownCursor { int col = 0, row = 0; bool visible = false; } shown_cursor_;
    bool                  frame_late_ = false;
    std::uint64_t         frames_opened_ = 0;
    mutable std::uint64_t mm_hist_key_ = 0;     ///< what the minimap's history bins were made from
    mutable std::size_t   mm_hist_runs_ = 0;    ///< runs [0, this) bin history rows only
    mutable int           mm_live_bucket_ = 0;  ///< first bucket that samples a live row
    mutable std::uint64_t mm_version_ = 0;      ///< bumps when the runs change
    mutable std::uint64_t mm_shape_key_ = 0;    ///< history's shape at the last full bin (size, width, palette, rewrites)
    mutable std::uint64_t mm_pushed_ = 0;       ///< toe's pushed_rows() the bins stand for
    /// The live buckets, from mm_live_bucket_ on: the tokens of the rows each
    /// sampled (0: none) and its runs, counted from mm_hist_runs_.
    struct MinimapBin { std::uint64_t name = 0; std::uint32_t first = 0, count = 0; };
    mutable std::vector<MinimapBin> mm_bins_;
    // commands(), built once per change of the command log (the view asks
    // several times a frame: tabs, minimap, busy state)
    mutable std::vector<Command> cmds_;
    mutable std::uint64_t cmds_gen_ = ~std::uint64_t{0};
    mutable const void*   cmds_src_ = nullptr;
};

}  // namespace hand

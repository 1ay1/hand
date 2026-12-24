#pragma once
// hand::app model — everything hand knows, as plain typed data.
//
//   Session   one tab: its pty, its screen, and what animates over it  (model/session.hpp)
//   Tabs      the sessions in strip order, and which is in front     (model/tabs.hpp)
//   Model     the window: config, the tabs, and what sits over and beside
//             them -- the strip, the dialog, the settings
//
// A mode that may be absent is an optional, never a bool next to its data:
// `copy` is engaged exactly while copy mode is on; `ask` exactly while a
// dialog is asking. What a value means is in its type.

#include <hand/app/model/chrome.hpp>
#include <hand/app/model/modes.hpp>
#include <hand/app/model/ssh.hpp>
#include <hand/app/model/tabs.hpp>
#include <hand/config/config.hpp>
#include <hand/core/pty.hpp>
#include <hand/core/term.hpp>
#include <hand/core/types.hpp>

#include <mayag/mayag.hpp>
#include <mayag/widget/terminal_view.hpp>

#include <cstdint>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hand {

/// The world a run starts in, read ONCE by main (src/cli/env.cpp) and handed
/// in as Flags: update and view never ask the OS for any of it.
struct Env {
    std::string   home;            ///< ~ for paths (%USERPROFILE% on Windows: ssh's home)
    std::string   shell;           ///< the shell an empty shell setting means ($SHELL; Windows: pwsh, ...)
    std::string   host_name;       ///< this machine (is an OSC 7 host here?)
    std::string   cwd;             ///< where hand started (a shell that reports no directory is here)
    std::string   config_path;     ///< hand.vibe
    std::int64_t  wall_epoch_ms = 0;   ///< the wall clock when the run began (unix ms)
    std::uint64_t entropy = 0;     ///< seeds what must be unguessable (DEC 2034 tokens)
    /// How long a new grid size must hold before the pty is told (ms; 0 =
    /// at once). A pty that repaints its whole viewport after every resize
    /// (ConPTY) answers each size of a drag with a repaint; one that lands
    /// after the grid has moved on to another size scrolls copies of lines
    /// into the scrollback. Told only once the size settles, it repaints
    /// once, at the size the grid has (foot's resize-delay-ms).
    int           resize_settle_ms = 0;
    /// The keyboard conventions shortcuts are SHOWN in (⌘P vs Ctrl+P). Keys
    /// themselves carry theirs (Mods.keymap); a test sets this to draw the
    /// other platform's hints on any machine.
    mayag::Keymap keymap = mayag::native_keymap();
    /// The desktop's light / dark is watched (colors.pair). Off in scripted
    /// runs: they are told it (HAND_APPEARANCE, Desktop messages).
    bool          watch_desktop = true;
    /// A blink fading with nothing else moving steps on a 33 ms timer, not
    /// the display's clock. Off in scripted runs: their frames are driven
    /// faster than real time, and a real timer would land anywhere.
    bool          blink_timer = true;
    /// The run is in real time, and what is paced by the real clock is: the
    /// minimap follows streaming output a tenth of a second behind
    /// (detail::pace_minimap), and a line of output glides in only when none
    /// came just before it (App::update(Output)). Off in scripted runs, as
    /// the blink's timer is: there every output's frame shows the map as it
    /// then is, and whether a line glides is the model's alone to say.
    bool          real_time = true;
    /// Keep one shell started and waiting for the next tab or pane (where a
    /// shell is slow to come up: PowerShell, ~600 ms). See Model::spare.
    bool          spare_shell = false;
    /// tabs.keep may be honoured: off in scripted runs (the self-test and
    /// shots own their shells; HAND_KEEP=1 turns it on for one).
    bool          keeper = false;
    /// ...at this address ("": this user's keeper; HAND_KEEP_ADDRESS)
    std::string   keep_address;
};

/// One shell kept started and waiting (Env::spare_shell), so a new tab or
/// pane shows a prompt at once. The drain hands it to the next plain launch
/// of the same program and warms a replacement (fx::warm, a jaal task: it
/// answers SpareReady). A launch of another program starts cold and re-aims
/// the spare at it. Plain model state: no lock, no thread of hand's own.
struct SpareShell {
    std::optional<Launch> launch;   ///< what the spare runs (or is being started as)
    PtyRef                pty;      ///< the waiting shell, once it is up
    bool                  reflow_aware = false;
    bool                  kept = false;      ///< a keeper tab (ephemeral until a tab takes it)
    std::uint64_t         kept_tab = 0;      ///< ...its id there, and the keeper's address
    std::string           kept_address;
    bool                  warming = false;   ///< a warm effect is in flight
};

/// The window: config, its tabs, and what sits over and beside them.
struct Model {
    Config                  cfg;
    Env                     env;                  ///< from Flags
    std::shared_ptr<const mayag::typo::FontStack> fonts;   ///< from Flags: what cells are measured with
    /// What each typeface-menu preview role holds (App::sync_font_previews):
    /// the family, and whether its face is in the stack yet.
    std::vector<FontPreview> font_previews;
    // time, stamped by App's root update from the step time jaal passes in
    // (never read from a clock): every message one step folds agrees on it
    mayag::SteadyClock::time_point now{};          ///< this step
    mayag::SteadyClock::time_point began{};        ///< the first step (wall_ms counts from here)
    std::int64_t            wall_ms = 0;          ///< this step on the wall clock (unix ms): command timings, "3h ago"
    bool                    probe_due = false;    ///< a Probe is scheduled (output came: what runs may have changed)
    bool                    resize_due = false;   ///< a ResizeSettle is scheduled (a grid size waits to reach its pty)
    SpareShell              spare;                ///< a shell started ahead (Env::spare_shell)
    /// tabs.keep, at start: the first tab's shell waits for the keeper's
    /// answer (KeptTabs) -- the last window's tabs, if any, come back instead.
    std::optional<Launch>   first_launch;
    Palette                 palette;
    mayag::Vec2             win{800, 540};        ///< the window
    float                   dpi = 1.0f;           ///< the window's device px per logical px: cells are whole device px
    mayag::Vec2             size{800, 500};       ///< the focused pane (the whole terminal area when the tab is not split)
    mayag::Vec2             area{800, 500};       ///< the terminal area: the window below the tab strip, every pane of the tab
    mayag::Rect             pane{0, 0, 800, 500}; ///< where the focused pane sits in `area` (its size is `size`)
    bool                    placed_full = false;  ///< the grid was last placed for a full-screen program (fit: centred, no gutter)
    /// A divider between panes being dragged: which split (child indices from
    /// the root), its ratio at the press, and the room it divides (px).
    struct PaneDrag { std::vector<int> path; float ratio0 = 0.5f; float span = 1.0f; bool across = true; };
    std::optional<PaneDrag> pane_drag;
    float                   font_size = 13.0f;    ///< cfg.font_size, or zoomed
    float                   ui_font_size = 12.5f; ///< cfg.ui_font_size, or zoomed (ctrl+shift +/-)
    bool                    focused = true;
    std::string             preedit;              ///< the input method's composition, drawn at the cursor (not yet typed)
    bool                    cursor_on = true;
    /// The blink's phase restarts on every key, click, focus change and
    /// output that finds it off (kitty's cursor_blink_zero_time): its timer
    /// is re-armed (a Blink carries the serial it was armed with; a stale one
    /// is dropped), so a cursor never vanishes the instant after a keystroke.
    std::uint64_t           blink_serial = 0;
    bool                    blink_armed = false;
    // SGR 5/6: blinking text's phase, and its timer (armed only while the
    // screen shows some)
    bool                    text_blink_on = true;
    bool                    text_blink_armed = false;
    std::uint64_t           text_blink_serial = 0;
    // Inline pictures: the next texture id (a range of its own), and the
    // animation timer (armed while a picture on screen animates)
    std::uint32_t           next_pic_tex = 0x68000000u;
    bool                    pic_frame_armed = false;
    std::uint64_t           pic_frame_serial = 0;
    bool                    blink_reset = false;
    /// The fade between on and off: where it started and when (motion clock).
    float                   blink_from = 1.0f;
    double                  blink_flip_at = 0.0;
    /// The cursor stops blinking after a while with no keys and no output
    /// (GTK's cursor-blink-timeout): an idle window then draws no frames at
    /// all. `blink_seen` is what the front tab looked like at the last blink
    /// (content epoch, cursor, keys typed); `blinks_idle` how many blinks it
    /// has stayed so.
    std::uint64_t           blink_seen = 0;
    int                     blinks_idle = 0;
    /// The host was told a flood is ahead of the UI (mayag SetBacklog; session.cpp).
    bool                    backlog = false;
    std::uint64_t           keys_typed = 0;
    std::uint64_t           clip_serial = 0;   ///< paste-event passwords made so far (each one's seed)
    double                  time = 0.0;
    mayag::dsl::TermMetrics metrics{};            ///< cell size, from the font (fit())
    /// Where centring puts the grid's first cell (fit()); metrics.origin_x
    /// eases toward it, so an edge being dragged moves the text smoothly
    /// instead of a half-pixel creep and a half-cell snap per column.
    float                   origin_goal = -1.0f;
    float                   origin_goal_y = -1.0f;   ///< the same, down: rows fit whole, the rest split top and bottom
    Tabs                    tabs;                 ///< every tab, in strip order; never empty
    SessionIds              session_ids;          ///< hands out each new session's id
    StripModel              strip;                ///< the tab strip
    ArrangeModel            arrange;              ///< ctrl+shift+a: panes and tabs move, by mouse or keys
    MenuModel               menu;                 ///< right-click: what a pane or tab can do
    std::uint32_t           taught = 0;           ///< the tips shown this run (bits of detail::Tip): each once
    bool                    ctrl_held = false;    ///< ctrl is down: links are armed
    MinimapModel            minimap;
    std::uint64_t           clock = 0;            ///< 1 Hz: live timers, activity samples
    /// The size HUD, up after a resize changed the grid. It is still, so it
    /// takes no frames: HudExpired{hud_serial} takes it down 0.8 s later (a
    /// newer resize bumps the serial and keeps it up).
    bool                    hud_up = false;
    std::uint64_t           hud_serial = 0;
    bool                    sized_once = false;
    ToastModel              toast;
    /// Tabs just closed, still running for a moment (kUndoMs): Undo puts the
    /// last one back as it was -- its program never stopped, its screen kept
    /// filling. Each ends at its own deadline (ClosedDue{serial}).
    struct ClosedTab {
        Session       tab;
        std::size_t   at = 0;       ///< where it was on the strip
        std::uint64_t serial = 0;
        std::vector<SessionId> ended{};   ///< its panes whose programs left meanwhile: they do not come back
    };
    std::vector<ClosedTab>  closed;
    std::uint64_t           closed_serial = 0;
    static constexpr int    kUndoMs = 8000;
    /// Tabs put away (ctrl+shift+d): gone from the window, still running in
    /// their keeper -- here, or at their place. The menu lists them;
    /// ctrl+shift+r brings back the last (closed or put away, whichever was
    /// later: `serial` is closed_serial's). A new window brings back every
    /// tab no window shows, these too.
    struct AwayTab {
        std::uint64_t id = 0;         ///< the keeper's tab
        std::string   address;        ///< ...in the keeper at ("": this user's)
        std::string   title, place;   ///< as it was; where it runs ("": here)
        std::uint64_t serial = 0;
    };
    std::vector<AwayTab>    away;
    std::string             layout_saved;         ///< the layout the keeper has of this window (sent when it changes)
    // what floats over the terminal
    SettingsModel           settings;             ///< ctrl+,
    DialogModel             dialog;               ///< the one open question
    SshModel                ssh;                  ///< the host book; ctrl+shift+h, the hosts page

    /// The tab in front: what the keyboard, the mouse and the view act on.
    [[nodiscard]] Session& tab() noexcept { return tabs.active(); }
    [[nodiscard]] const Session& tab() const noexcept { return tabs.active(); }
    [[nodiscard]] std::size_t tab_count() const noexcept { return tabs.size(); }
    [[nodiscard]] std::size_t active() const noexcept { return tabs.index(); }
    [[nodiscard]] Session& at(std::size_t i) noexcept { return tabs[i]; }
    [[nodiscard]] const Session& at(std::size_t i) const noexcept { return tabs[i]; }
    [[nodiscard]] float strip_h() const noexcept;

    /// Every session: each tab's focused pane, then its other panes.
    template <class F> void each_session(F&& f) {
        for (std::size_t i = 0; i < tabs.size(); ++i) { Session& s = tabs[i]; f(s); for (Session& p : s.panes) f(p); }
    }
    template <class F> void each_session(F&& f) const {
        for (std::size_t i = 0; i < tabs.size(); ++i) { const Session& s = tabs[i]; f(s); for (const Session& p : s.panes) f(p); }
    }
    /// The tab a session is in (as its focused pane or another), by identity.
    [[nodiscard]] std::optional<std::size_t> tab_of(SessionId id) const noexcept {
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            if (tabs[i].sid == id) return i;
            for (const Session& p : tabs[i].panes) if (p.sid == id) return i;
        }
        return std::nullopt;
    }
    [[nodiscard]] Session* session(SessionId id) noexcept {
        const auto i = tab_of(id);
        if (!i) return nullptr;
        if (tabs[*i].sid == id) return &tabs[*i];
        for (Session& p : tabs[*i].panes) if (p.sid == id) return &p;
        return nullptr;
    }
    [[nodiscard]] const Session* session(SessionId id) const noexcept {
        const auto i = tab_of(id);
        if (!i) return nullptr;
        if (tabs[*i].sid == id) return &tabs[*i];
        for (const Session& p : tabs[*i].panes) if (p.sid == id) return &p;
        return nullptr;
    }
    /// The front tab is split into panes.
    [[nodiscard]] bool split() const noexcept { return !tab().panes.empty(); }
};

}  // namespace hand

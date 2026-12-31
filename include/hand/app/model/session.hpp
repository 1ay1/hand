#pragma once
// hand::model — one tab: its pty, its screen, and what animates over it.

#include <hand/app/ahead.hpp>
#include <hand/app/model/modes.hpp>
#include <hand/config/config.hpp>
#include <hand/core/pty.hpp>
#include <hand/core/term.hpp>
#include <hand/core/types.hpp>
#include <hand/ssh/hosts.hpp>

#include <mayag/mayag.hpp>

#include <unordered_map>
#include <mayag/widget/terminal_view.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hand {

/// A tab's panes (splits), as a tree. A leaf is one shell, by its session
/// id; a split puts its two children side by side (`across`) or one above
/// the other, `ratio` of the room to the first. Empty (no sid, no kids):
/// the tab is a single pane.
struct PaneTree {
    SessionId             sid = kNoSession;   ///< a leaf: whose pane
    bool                  across = true;      ///< a split: side by side (else stacked)
    float                 ratio = 0.5f;       ///< the first child's share of the room
    float                 shown = 0.5f;       ///< ...as drawn: eases to `ratio` (a new pane slides open)
    std::vector<PaneTree> kids;               ///< none (a leaf) or two
    [[nodiscard]] bool leaf() const noexcept { return kids.empty(); }
    [[nodiscard]] bool empty() const noexcept { return kids.empty() && sid == kNoSession; }
};

/// A tab's pty, owned JOINTLY by the tab and its reader thread. The fd is
/// closed (and the child hung up) only when the last of them lets go, so a
/// tab closed mid-read can never leave the reader on a closed -- or reused --
/// fd. Empty when the tab has no shell (it ended).
class PtyRef {
  public:
    PtyRef() = default;
    explicit PtyRef(mayag::CoOwned<Pty> p) : p_(std::move(p)) {}
    /// Start `spec` on a new pty: empty when it didn't start.
    [[nodiscard]] static PtyRef make(const PtySpec& spec) {
        auto p = mayag::CoOwned<Pty>::make(spec);
        return p->ok() ? PtyRef{std::move(p)} : PtyRef{};
    }
    [[nodiscard]] Pty* operator->() const noexcept { return &p_->get(); }
    [[nodiscard]] Pty& operator*() const noexcept { return p_->get(); }
    explicit operator bool() const noexcept { return p_.has_value(); }
    void reset() noexcept { p_.reset(); }
    /// Another owner, for the reader thread.
    [[nodiscard]] mayag::CoOwned<Pty> share() const { return *p_; }

  private:
    std::optional<mayag::CoOwned<Pty>> p_;
};

/// ssh to a host as a tab's program (no local shell around it). The effect
/// builds the argv (ssh_argv may create the control-socket directory).
struct SshTarget {
    Host     host;
    HostBook book;
    SshFlags flags;
};

/// The program a session asks for: a shell (with hand's integration if
/// asked; the effect resolves $SHELL), a `-e` command line, or ssh.
struct Launch {
    PtySpec                  spec;
    bool                     integrate = false;
    std::string              command_line;   ///< `-e "a b | c"`: run through the OS's runner (sh -c / cmd /c)
    std::optional<SshTarget> ssh;            ///< a host: ssh is the program
    /// tabs.keep: the program runs in the keeper (core/kept.hpp) and outlives
    /// this window; the window takes its pty over, as fast as its own.
    bool                     keep = false;
    std::string              keep_address;   ///< the keeper's ("": this user's)
    /// ...an existing keeper tab to take over instead of starting `spec`
    /// (0: none) -- the last window's, still running.
    std::uint64_t            adopt = 0;
    /// ...one another computer's window shows: it is asked for, and not had,
    /// no shell starts in its place (Spawned::refused).
    bool                     ask = false;
    /// ...at this place (the keeper reaches it by `ssh`'s host; ssh.keep_there):
    /// the program runs there, in that machine's keeper, and outlives this
    /// window, this keeper and the network. Not had: `ssh` runs here instead.
    std::string              place;
    /// ...and a tab kept there that no window shows is taken back instead of
    /// a new shell (connecting to the host again, from the hosts page).
    bool                     resume = false;
    /// ...and the window shows ssh's questions for it (a password, a new
    /// host key: kept::watch_places runs while it is reached). Not: ssh runs
    /// in BatchMode, and a host that needs a password is plain ssh instead.
    bool                     asks = false;
};

/// One tab: a shell on a pty, the screen toe keeps for it, and everything
/// that animates over it. Lives in Tabs; the window never holds one itself.
struct Session {
    SessionId               sid = kNoSession;     ///< stable id: routes pty output, keys the stream
    PtyRef                  pty;
    /// This tab is the settings (there is at most one; m.settings holds its
    /// state): a page of widgets, not a terminal -- its blank term only
    /// answers "the active tab" queries.
    bool                    settings = false;
    /// This tab is the hosts page (at most one; m.ssh.manager holds its state).
    bool                    hosts = false;
    /// This tab is the tabs page (at most one; m.ssh.tabs_page holds its state):
    /// every tab that runs, here and on the machines this one reaches.
    bool                    tabs_page = false;
    /// This pane was made to have a tab here that another window shows (the
    /// tabs page, the menu): the tab not had, the pane goes -- an empty pane
    /// with a card that asks again for what was just refused helps no one.
    bool                    brought = false;
    [[nodiscard]] bool page() const noexcept { return settings || hosts || tabs_page; }
    // What this tab wants of its pty. update only SAYS it (append bytes, ask
    // for a program, resize the term); App's root update turns the difference
    // into effects after every step (App::drain, src/app/fx/ performs them),
    // so no handler ever touches the pty itself.
    std::string             input;                ///< bytes for the pty, written after this step
    std::optional<Launch>   launch;               ///< start this (taken by the next drain)
    bool                    starting = false;     ///< asked for; its pty has not arrived yet
    int                     pty_cols = 0, pty_rows = 0;   ///< the size the pty was last told
    int                     size_cols = 0, size_rows = 0; ///< the grid size last seen by the drain...
    mayag::SteadyClock::time_point size_since{};      ///< ...and since when it has held (Env::resize_settle_ms)
    std::shared_ptr<Term>   term;
    hand::ahead::Ahead      ahead;                ///< a tab on another machine: what was typed and is not echoed yet
    std::string             title = "hand";       ///< OSC 0/2
    std::string             name;                 ///< a name the user gave the tab ("" = automatic)
    std::string             place;                ///< "": runs on this computer; else where (a keeper's place: "dev")
    double                  bell_at = -1.0;
    bool                    selecting = false;
    int                     mouse_button = -1;    ///< reported to the app while held
    /// Passive tracking (2029): the app heard this left press, so it hears the
    /// drag too -- and takes the gesture if it grabs the mouse mid-press.
    bool                    passive_press = false;
    int                     mouse_cell_col = -1, mouse_cell_row = -1;   ///< last motion reported (once per cell)
    bool                    search_open = false;
    mayag::TextEditState    search_query;
    std::string             hover_url;
    // smooth scrollback: the offset DRAWN (rows above live, fractional),
    // where it is heading, and the whole-row offset toe was last given
    float                   scroll_d = 0.0f, scroll_goal = 0.0f;
    int                     scroll_applied = 0;
    int                     new_below = 0;        ///< lines that arrived while scrolled back
    float                   wheel_acc = 0.0f;     ///< wheel rows owed to an app, not yet a whole notch
    float                   sel_edge = 0.0f;      ///< selection drag past an edge scrolls (rows/s, + = up)
    mayag::Vec2             sel_pos{};
    int                     sel_clicks = 0;       ///< 1 plain, 2 word, 3 line
    /// A plain drag selects between cell edges (kitty): where it was pressed,
    /// absolute row and edge column; edge < 0: not an edge drag.
    std::int64_t            sel_anchor_row = 0;
    int                     sel_anchor_edge = -1;
    std::uint64_t           rows_trimmed = 0;     ///< Term::trimmed_rows() the absolute rows here (the anchor's, copy mode's) are counted from
    mayag::Vec2             sel_down{};           ///< where the press was (terminal coords): a drag must leave it
    float                   tail_t = 0.0f;        ///< the live tail, 0..1 (eased)
    float                   sticky_t = 0.0f;      ///< the sticky command header, 0..1 (eased)
    float                   cur_a = 1.0f;         ///< the cursor's opacity: the blink, faded
    motion::State           fx;                   ///< cursor physics + particles
    motion::Trail           trail;                ///< kitty's cursor trail (corners, cells)
    std::uint64_t           trail_cmd = 0;        ///< the newest command it last saw finish (a prompt jump)
    std::uint64_t           trail_shape = 0;      ///< cols, rows it last saw (a resize: no trail)
    double                  active_at = -10.0;    ///< last keystroke / output
    std::int64_t            out_ms = -1;          ///< wall ms of its last output (is it streaming?)
    std::int64_t            grew_ms = -1;         ///< wall ms a line last scrolled in at the live screen (a stream snaps, a lone line glides)
    /// The minimap while output streams (detail::pace_minimap): the wall ms it
    /// was last brought up to date, and whether the view shows it as it was
    /// then. Thousands of bars are not rebuilt for every line of a build log:
    /// the map follows a tenth of a second behind, and is exact once it stops.
    std::int64_t            map_ms = -1;
    bool                    map_held = false;
    float                   out_shift = 0.0f;     ///< a new line at the live prompt: rows still to glide up
    float                   cur_x = 0.0f, cur_y = 0.0f;   ///< the smooth cursor, in cells
    bool                    cur_known = false;
    std::uint64_t           sticky_id = 0;        ///< the command the sticky header shows
    std::uint64_t           notified = 0;         ///< the last command reported on
    // The clipboard, as its program may read it (OSC 52 / 5522; app/clipboard_ask.cpp)
    std::int64_t            paste_key_ms = -1;    ///< wall ms a paste key (ctrl+v, alt+v) last went to it: a read soon after is the user's
    std::string             paste_pw;             ///< the one-time password its last paste event carried (mode 5522)
    std::int64_t            paste_pw_ms = -1;     ///< ...and when
    bool                    clip_trusted = false; ///< "always, for this tab": reads go through unasked
    std::vector<std::string> clip_pws;            ///< passwords (an editor's, OSC 5522 pw=) allowed for good
    std::optional<CopyMode> copy;                 ///< engaged: copy mode is on
    double                  copy_flash_at = -10.0;
    std::optional<HintMode> hint;                 ///< engaged: hints are showing
    // what the tab strip shows while it is in the background
    bool                    unread = false;
    bool                    bell = false;
    Progress                progress{};           ///< the program's, from OSC 9;4 (the tab's ring fills)
    double                  note_at = -10.0;      ///< when its last desktop notification went out (a flood is held to a few)
    /// Output since the tab opened. Never reset: the activity sample keeps its
    /// own mark, so a reader of the total (the echo gate, flood's MB/s) can't
    /// race the 1 Hz sample -- it did, and a key's echo read as lost.
    std::uint64_t           bytes = 0;
    std::uint64_t           bytes_sampled = 0;    ///< `bytes` at the last activity sample
    // tabs.keep: where this window stands in its kept tab's output (THP
    // offsets: kept_origin + bytes - kept_base), and the last checkpoint
    bool                    kept = false;         ///< the pty is a keeper tab's (core/kept.hpp)
    std::uint64_t           kept_tab = 0;         ///< ...its id in the keeper (0: not known)
    std::string             kept_address;         ///< ...and the keeper's address ("": this user's)
    std::uint64_t           kept_origin = 0;      ///< the tab offset of the kept pty's first byte here
    std::uint64_t           kept_base = 0;        ///< `bytes` when that byte came
    std::uint64_t           kept_saved = 0;       ///< `bytes` at the last checkpoint sent
    /// Where the screen a checkpoint holds stands: before what is not whole yet.
    [[nodiscard]] std::uint64_t kept_at() const { return kept_origin + (bytes - kept_base) - std::min(term->unfinished(), bytes - kept_base); }
    bool                    lent = false;         ///< a window on another computer has this kept tab (TabWanted): no pty here until taken back
    bool                    lent_seen = false;    ///< ...and the keeper has said so since (LentNews): once it stops saying so, that computer let go
    std::string             lent_to;              ///< ...that computer, as it names itself ("": not said)
    bool                    lent_far = false;     ///< ...it is another computer (not a window of this one)
    bool                    flush_due = false;    ///< its pty is flushed again in a moment (PtyWaits)
    std::vector<float>      activity;             ///< output rate, one sample a second
    // what runs in it, as the last probe found (Probe / Probed)
    std::string             proc;                 ///< the foreground process ("fish", "nvim")
    std::string             proc_cwd;             ///< the shell's folder by the OS, for when it never said (no OSC 7 yet)
    // ssh: the destination (launched by hand, or found by watching an `ssh host` typed in it)
    std::optional<Host>     remote;
    Remote                  link;
    double                  opened_at = 0.0;      ///< the tab's own entrance animation
    // snapshot cache: a pure function of the term and the decorations, keyed
    mutable std::shared_ptr<mayag::dsl::TermGrid> grid;         // memo: equals recomputing it (its rows move into the next one)
    mutable std::uint64_t   grid_key = 0;                       // memo: what `grid` was made from
    /// A tab another window shows, followed live here (tabs.mirror): its screen
    /// as its keeper has it now, cut to this pane around its cursor (TabLook).
    /// Drawn in place of this pane's own still while it is shown elsewhere.
    std::shared_ptr<const mayag::dsl::TermGrid> mirror;
    int                     mirror_cols = 0, mirror_rows = 0;   ///< ...the size it has there
    /// Inline pictures (kitty graphics, sixel) on the GPU: toe's image id ->
    /// the texture `image(tex)` draws, and the pixels' version it holds.
    struct PicTex { std::uint32_t tex = 0; std::uint64_t version = 0; };
    std::unordered_map<std::uint64_t, PicTex> pics;
    std::uint64_t           pics_rev = ~std::uint64_t{0};      // toe's pictures_revision() they match
    mutable bool            grid_live = false;                  // memo: `grid` shows the live screen (not scrolled back)
    /// memo: the live tail's rows, and what they were cut from (epoch, rows).
    /// Held while a synchronized frame is open, as `grid` is: a tail cut
    /// mid-repaint showed the app's half-drawn rows for a frame.
    mutable std::shared_ptr<const mayag::dsl::TermGrid> tail_grid;   // memo: the tail's rows
    mutable std::uint64_t   tail_key = 0;                            // memo: what `tail_grid` was cut from
    // ── splits ── The session in a tab's slot is the tab's FOCUSED pane (so
    // m.tab() is what the keyboard, the mouse and the view act on, split or
    // not); it holds the tab's other panes and how they share the tab.
    // Focusing another pane swaps the two sessions; these move with the slot.
    std::vector<Session>    panes;                ///< the tab's other panes (on the slot's session only)
    PaneTree                layout;               ///< how the tab's panes share it (empty: one pane)
    bool                    zoomed = false;       ///< the focused pane fills the tab
    float                   focus_t = 1.0f;       ///< 1 focused .. 0 not, eased: an inactive pane fades back
};

}  // namespace hand

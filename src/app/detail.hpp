#pragma once
// hand::app::detail — what the update/input/view files share: queries over the
// model and small mechanics. Internal: not part of hand's interface.

#include <hand/app.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace mayag::dsl { struct CornerControlsProps; }

namespace hand::detail {

using mayag::Sink;
using mayag::FontFamily;

/// The minimap's widths, from the settings (scrollback.minimap_*): at rest,
/// open ("never" opens no wider than at rest), where it's heading now, and
/// what the grid gives up for it (all of it when it's always open: the map
/// never covers text then).
inline float mm_rest(const Config& c) { return std::clamp(c.minimap_rest, 4.0f, 24.0f); }
inline float mm_open(const Config& c) {
    return c.minimap_open == 2 ? mm_rest(c) : std::max(std::clamp(c.minimap_width, 48.0f, 240.0f), mm_rest(c));
}
inline float mm_goal(const Model& m) {
    return m.cfg.minimap_open == 1 || (m.cfg.minimap_open == 0 && m.minimap.open) ? mm_open(m.cfg) : mm_rest(m.cfg);
}
inline float mm_reserve(const Config& c) { return !c.minimap ? 0.0f : c.minimap_open == 1 ? mm_open(c) : mm_rest(c); }

/// How a room is shared out between the grid and its edges -- the ONE rule,
/// for the focused pane (fit) and every other pane (the view):
///   left   the padding, or the mark gutter if that is wider
///   right  the padding, or the minimap's resting strip if that is wider
///   top, bottom  the padding
/// The marks and the strip are drawn IN the padding, not beside it: added to
/// it, the sides of an 8 px padding came to 20 px each and top and bottom to
/// 10. (A map that is always open is a panel: the padding is kept beside it.)
/// Every whole cell that fits is the grid's. What is left -- less than one
/// cell each way -- is split evenly between the two sides, so the grid sits
/// centred and padding 0 means the text runs to within half a cell of every
/// edge. Nothing is reserved twice: the gutter used to be mirrored onto the
/// right edge (10 px drawn as nothing) and the vertical remainder all sat at
/// the bottom, so the bottom gap swung between `padding` and padding + a line.
/// `full`: a full-screen program is on (the alternate screen). It has no
/// marks and no minimap, so the room kept for them is shared evenly too: the
/// same columns, dead centre (it never resizes on the way in or out).
struct GridSides { float left = 0.0f, right = 0.0f; };
inline GridSides grid_sides(const Config& c) {
    const float pad = std::max(c.padding, 0.0f), map = mm_reserve(c);
    return {std::max(pad, c.shell_marks ? 10.0f : 0.0f), c.minimap && c.minimap_open == 1 ? pad + map : std::max(pad, map)};
}
struct GridPlace { int cols = 2, rows = 1; float x = 0.0f, y = 0.0f; };
inline GridPlace grid_place(const Config& c, mayag::Vec2 room, float cw, float ch, float dpi, int cols = 0, int rows = 0,
                            bool full = false) {
    const float pad = std::max(c.padding, 0.0f);
    const auto [left, right] = grid_sides(c);
    const float aw = std::max(room.x - left - right, 0.0f), ah = std::max(room.y - 2.0f * pad, 0.0f);
    GridPlace g;
    g.cols = cols > 0 ? cols : std::max(2, static_cast<int>(aw / std::max(cw, 1.0f)));
    g.rows = rows > 0 ? rows : std::max(1, static_cast<int>(ah / std::max(ch, 1.0f)));
    const auto half = [&](float slack) { return std::round(std::max(slack, 0.0f) * 0.5f * dpi) / std::max(dpi, 0.5f); };
    g.x = full ? half(room.x - static_cast<float>(g.cols) * cw) : left + half(aw - static_cast<float>(g.cols) * cw);
    g.y = pad + half(ah - static_cast<float>(g.rows) * ch);
    return g;
}
/// A full-screen program is on this session's screen (vim, Emacs, htop).
inline bool full_screen(const Session& se) { return se.term && se.term->alt_screen(); }
/// The cursor is somewhere you can see it: not hidden by the program (most
/// full-screen ones do), nor scrolled out below the view.
inline bool cursor_in_view(const Session& se) {
    if (!se.term) return false;
    const auto cur = se.term->cursor();
    return cur.visible && cur.row + se.term->scroll_offset() < se.term->rows();
}
/// The settings page's widest: past it, a centred column (sidebar + rows).
/// Wide enough for the Theme page's picker beside its readouts and a
/// 62-column sample terminal, without stretching a row's title from its control.
inline constexpr float kSettingsColumn = 1180.0f;

struct Risk { bool flag = false; std::string note; };

/// Where the terminal starts (the strip may sit above it or below it).
float term_top(const Model& m);
/// Something other than a terminal has the keys: the settings tab or a
/// question -- no cursor of a shell shows or blinks.
inline bool modal_open(const Model& m) {
    return m.settings.open || m.dialog.ask.has_value();
}
/// The cursor has stopped blinking: nothing typed or printed for ~10 s.
bool blink_resting(const Model& m);
/// The blink's phase as drawn: lit unless it is blinking AND in its off half
/// (a resting blink is lit, whatever phase it stopped in).
inline bool cursor_lit(const Model& m) {
    return m.cursor_on || !m.focused || !m.cfg.cursor_blink || blink_resting(m);
}
/// The blink's phase restarts (kitty: cursor_blink_zero_time = now): lit,
/// at full strength, for a whole interval before it next goes out.
inline void wake_blink(Model& m) {
    m.cursor_on = true;
    m.blink_from = 1.0f;
    m.blink_reset = true;
    m.blinks_idle = 0;
}
bool in_strip(const Model& m, float y);
/// Is this window point on the tab strip? (it spans the content column only)
bool in_strip(const Model& m, mayag::Vec2 p);
/// The tab as a terminal: itself, or null for the settings tab.
const Session* terminal_of(const Model& m, const Session& se);
Session* terminal_of(Model& m, Session& se);
/// The foreground process of a session's shell, as the last probe found it.
const std::string& fg_process(const Session& se);
/// A kept tab as its keeper lists it now (what runs in it, where): for a tab on
/// another machine, the only word on that. Null: not kept, or not listed here yet.
const kept::Row* kept_row(const Model& m, const Session& se);
/// Whether a keeper's row is one more of a tab listed already: one machine linked
/// under two names has its tabs under each, and they are shown under one.
bool listed_twice(const Model& m, const kept::Row& k);
/// Where a session's shell is on this machine: what it said (OSC 7), else
/// what the OS says (a shell without hand's integration, a kept tab's screen
/// from before, an `ssh` typed in it).
std::string cwd_of(const Model& m, const Session& se);
/// The minimap maps the normal screen's history: a full-screen app (the
/// alternate screen: vim, htop, cmatrix) owns the whole window and gets none.
/// The command whose output is under the top of the view, when the sticky header applies.
std::optional<Term::Command> sticky_of(const Model& m);
/// "12.3s", "4m05s", "1h02m"
std::string pretty_ms(std::int64_t ms);
/// A path for a header: $HOME as ~, long ones keep their last two parts.
std::string short_path(const Model& m, std::string p);
/// Does this pasted line deserve a second look?
Risk risk_of(const std::string& l);
std::vector<std::string> split_lines(const std::string& text);
bool is_shell(const std::string& p);
/// What a tab is busy with ("" = just a prompt), and for how long.
std::string busy_of(const Model& m, const Session& se, std::string* elapsed);
bool minimap_on(const Model& m);
/// `se` took output: does the frame that shows it bring the minimap up to
/// date, or draw it as it was (Session::map_held)?
void pace_minimap(Model& m, Session& se);
/// The width the minimap (scrollbar) owns at the right edge right now (0 = none).
float minimap_w(const Model& m);
/// No strip and no system title bar: the window's buttons float in the
/// top-left corner, over what is there.
bool corner_buttons(const Model& m);
mayag::dsl::CornerControlsProps corner_props(const Model& m);
/// Is this window point on the corner buttons?
bool in_corner(const Model& m, mayag::Vec2 p);
/// The live tail shows while you read history and the live prompt is off screen.
bool tail_wanted(const Model& m);
/// How far below its row the grid is drawn (0..1): a scroll glide between rows
/// plus the glide of a freshly arrived line at the live prompt.
float draw_frac(const Model& m);
/// The viewport row under window y, through a smooth-scroll glide (the grid is
/// drawn up to a row lower mid-glide). May be -1: the row just above the view.
int view_row(const Model& m, float y);
/// Selecting into the top/bottom margin scrolls; the further out, the faster.
float edge_speed(const Model& m, float y);
int cell_of(float v, float origin, float size, int max);
FontFamily family_of(const Config& c);
/// The settings tab is on its Theme page (not searching): the page's keys
/// and text go to the theme editor.
bool theme_page(const Model& m);
/// Advance of one terminal cell at `size` px, in the configured family.
float cell_width(const Model& m, float size);
/// The terminal's cell at `size` px: what terminal_view measures and draws
/// (whole device pixels, the face's own baseline and decoration metrics).
mayag::dsl::TermCellMetrics cell_metrics(const Model& m, float size);

// mechanics shared by several update files
/// Bring tab `i` to the front.
void activate(Model& m, std::size_t i);
/// Put `ns` in a new pane beside the front tab's focused one (`across`:
/// side by side, else stacked) and focus it; empty when there is no room.
App::Cmd split_with(Model& m, Session ns, bool across);

// ── closed tabs, held for an undo (src/app/tabs.cpp) ──
/// How many closed tabs wait for an undo at once; one more ends the oldest.
inline constexpr std::size_t kMaxClosed = 5;
/// How many put-away tabs the menu lists (older ones still run: a new window has them back).
inline constexpr std::size_t kMaxAway = 9;
/// Held tabs end now -- `serial`'s, or (0) every one: their programs' ends,
/// for the world lane (a pty's teardown may wait on its shell).
std::vector<App::Cmd> end_closed(Model& m, std::uint64_t serial = 0);
/// A held tab's session by id (a pane of one too), or nullptr: its output
/// still lands on its screen while it waits.
Session* closed_session(Model& m, SessionId sid);
/// A keeper's tab into session `se` (its pty is taken over, as the program
/// runs on): the last window's, a host's, one put away.
void adopt_kept(Model& m, Session& se, const msg::KeptTab& t, Launch l);
/// A window opened for one machine's tabs (`hand --tabs-of`, SshModel::gather)
/// or for chosen ones (`hand --tab`, SshModel::gather_keys): once their keeper
/// has listed them they open here, in place of the tab the window started
/// with. Called as the keepers' news comes. `force`: the wait is over -- the
/// chosen ones that are listed by now, the rest let be.
App::Cmd gather_tabs(Model& m, bool force = false);
/// The window's tabs and splits, as the keeper keeps them (layout_kept.cpp).
std::string window_layout(const Model& m);
/// Free keeper tabs back where `blob` had them -- split, named, in order --
/// taking them from `pool` (what is left: loose tabs). The first goes into
/// the home tab when it waits empty (`home_free`). How many tabs it made.
std::size_t restore_layout(Model& m, std::vector<msg::KeptTab>& pool, std::string_view blob, const Launch& first, bool home_free);
/// Can pane `se` be put away (ctrl+shift+d)? Its program runs in a keeper
/// that knows it; else why not, for the toast.
std::string cannot_put_away(const Session& se);

// ── ssh (src/app/ssh.cpp) ──
/// Where the host book comes from: ~/.ssh under the run's home, hosts.vibe
/// beside hand.vibe (a scripted run, with no hand.vibe of its own: nowhere).
HostSources host_sources(const Model& m);
/// A remote's environment: what hosts.vibe says, else what its name suggests.
HostEnv remote_env(const Model& m, const Host& h);
/// The wall clock, in unix seconds (hosts' "last used").
std::int64_t unix_now(const Model& m);
/// Seconds since the run began, by the step clock: what an ssh tab's link
/// schedules on (a drop, the next try, its countdown). Not m.time, which
/// only moves with animation frames: an idle or hidden window draws none,
/// and a dropped tab in it would never come due.
double link_clock(const Model& m);
/// A row of the tabs page (ctrl+shift+l): a tab that runs, and where it is shown.
struct TabRow {
    enum class Where : std::uint8_t {
        here,         ///< a pane of this window
        window,       ///< another window of this computer shows it
        background,   ///< no window shows it: its program runs on, in its machine's keeper
        lent,         ///< this computer's, shown only on another (`by`)
        there,        ///< a window on its own machine shows it, and can be asked for it
        third,        ///< a window on another computer shows it (`by`)
        stuck,        ///< a window on its own machine shows it, and that hand cannot be asked
        offline,      ///< its machine cannot be reached now: it runs on there
        unlinked,     ///< not a tab: a machine this one has been to and is not linked to now (`by`: what is under way)
    };
    std::string   machine;          ///< "": this computer; else where it runs ("dev")
    std::string   address;          ///< its keeper's, as Session::kept_address has it
    std::uint64_t tab = 0;          ///< the keeper's id (0: a tab no keeper holds)
    SessionId     sid = kNoSession; ///< its pane in this window, if it has one
    std::size_t   index = 0;        ///< ...and that pane's tab in the strip
    std::string   name, folder, program;
    std::string   title;            ///< what its program calls it ("": it never said): `name` falls back to the program or the folder
    Where         where = Where::here;
    std::string   by;               ///< lent, third: that computer's name ("": not said)
    std::string   tail;             ///< what it shows now (TabGlance): its last line -- or, `found`, the line that has what was typed
    bool          found = false;    ///< listed for what is on its screen, not for its name
    bool          printing = false; ///< it printed in the last moments
    bool          head = false;     ///< the first row of its machine
    bool          marked = false;   ///< marked on the page (TabsAct): what is done next is done to it too
    bool          armed = false;    ///< del was pressed on it: again ends it
    bool          ending = false;   ///< asked to end, and still listed
    /// What the page knows it by (a machine to link has none: tab 0, no session).
    [[nodiscard]] SshModel::TabsPage::Key key() const { return sid != kNoSession ? SshModel::TabsPage::Key{.sid = sid} : SshModel::TabsPage::Key{.address = address, .tab = tab}; }
    /// Can it be ended from here: a pane of this window, or a tab a keeper in reach holds.
    [[nodiscard]] bool endable() const { return where == Where::here ? sid != kNoSession : tab != 0 && where != Where::offline && where != Where::unlinked; }
    [[nodiscard]] std::string state(std::size_t tabs) const;   ///< "in this window · tab 2", "on laptop" ...
    [[nodiscard]] std::string verb() const;                    ///< what enter does: "go to", "bring here" ... ("": nothing)
};
/// Every tab that runs, as far as this window knows: its own, this
/// computer's keeper's and each place's -- this computer first, narrowed by
/// what was typed on the page.
std::vector<TabRow> tab_rows(const Model& m);
/// The tabs page's text, a row's height, and that of a machine's head: as they are drawn, and scrolled by.
struct TabsSizes { float text = 0.0f, row = 0.0f, head = 0.0f; };
TabsSizes tabs_sizes(const mayag::Theme& t);
/// The tab the page's preview follows through its keeper (fx::watch_look):
/// the selected row's, when a keeper holds it, it can be reached, and this
/// window has no live screen of it. None: the page is not in front, or the
/// row is a tab of this window (drawn from its own screen) or no tab at all.
struct LookAt {
    std::string address;
    std::uint64_t tab = 0;
    friend bool operator==(const LookAt&, const LookAt&) = default;
};
std::optional<LookAt> look_target(const Model& m);
/// The tabs in view in this window that another window shows now, to follow
/// live through their keepers (tabs.mirror): the front tab's panes.
std::vector<LookAt> mirror_targets(const Model& m);
/// The part of a screen `vc` x `vr` cells big that has its cursor: the top-left
/// when the cursor is in it, else the rows that end at the cursor's.
mayag::dsl::TermGrid cut_grid(const mayag::dsl::TermGrid& g, int vc, int vr);
/// The tabs page's selection stays on its tab while the rows move under it: a
/// keeper's news re-sorts them (a tab another window just took goes up its
/// machine's list), and the keys are on a tab, not on a line number. Made
/// before the model changes; puts the selection back as it goes.
class KeepSelected {
  public:
    explicit KeepSelected(Model& m);
    ~KeepSelected();
    KeepSelected(const KeepSelected&) = delete;
    KeepSelected& operator=(const KeepSelected&) = delete;

  private:
    Model& m_;
    bool on_ = false;
    SessionId sid_ = kNoSession;
    std::uint64_t tab_ = 0;
    std::string address_, machine_;
    float top_ = 0.0f;   ///< where in the list its row was
};
/// The book as the hosts page shows it: every host, with its live tabs,
/// link and tunnels.
std::vector<mayag::dsl::SshHost> host_rows(const Model& m);
/// Run ssh to `h` as `se`'s program, in folder `cwd` there (its terminal
/// keeps whatever it shows).
void start_ssh(Model& m, Session& se, const Host& h, const std::string& cwd = {});
/// Where an ssh tab's shell is, on its machine ("" when it never said).
std::string remote_cwd(const Model& m, const Session& se);
/// What a remote tab's second line says: user@host, or how the link is doing.
std::string link_line(const Model& m, const Session& se);
/// A tab kept on another machine whose link is down (its keeper says so):
/// that place's link; nullptr when up, unknown, or the tab runs here.
const SshModel::PlaceLink* place_down(const Model& m, const Session& se);
/// ms to where a tab's program runs and back, as last measured; 0: not known, or it runs here.
int trip_of(const Model& m, const Session& se);
/// What is drawn of a tab on another machine before its echo is here (hand/app/ahead.hpp).
std::optional<ahead::Over> typed_ahead(const Model& m, const Session& se);
/// The cursor where it is drawn: after what was typed ahead.
Term::Cursor cursor_of(const Model& m, const Session& se);
/// The echo of a keystroke moved the cursor: it is there at once (session.cpp).
void settle_typed_cursor(const Model& m, Session& se);
/// The timer what was typed ahead asks for, if one is due.
App::Cmd ahead_due(const Model& m, Session& se);
/// A tab a window on another computer took -- one kept on a place (its
/// keeper says so) or one of this machine's (Session::lent): this pane no
/// longer follows it until taken back.
bool taken_elsewhere(const Model& m, const Session& se);
/// ...and where it is shown now, as said after "open ": "on laptop" (that
/// computer's own name), "in a window there", "on another computer".
std::string shown_where(const Model& m, const Session& se);
/// The tabs at `place` open in a window there and not in this one.
std::vector<kept::PlaceNow::Open> open_there(const Model& m, const std::string& place);
/// What such a tab is called: its title, else its program, else its folder.
std::string open_name(const kept::PlaceNow::Open& t);
/// Just connected to a place where tabs are open: offer to bring them, once.
void offer_open(Model& m);
/// This machine's tabs that only another computer shows and this window has
/// no pane for, each with its keeper's address.
std::vector<std::pair<std::string, kept::PlaceNow::Open>> out_there(const Model& m);
/// A pane whose tab went to another computer (Session::lent) that no
/// computer shows any more: that one slept, or closed its window.
bool lent_free(const Model& m, const Session& se);
/// You are at this window (it got the focus, a tab came to the front, a key
/// in such a pane): every such pane carries on here, unasked.
void come_home(Model& m);
/// ssh's question the window shows now (the oldest still open), or null.
const kept::Question* asking(const Model& m);
/// ...and it has the keyboard: no dialog over it.
bool takes_answer(const Model& m);

// ── panes (src/app/panes.cpp) ──
/// One pane's place, and a divider: the split it belongs to (child indices
/// from the root), its axis, where the boundary runs, and the room it divides.
struct PaneBox { SessionId sid; mayag::Rect r; };
struct Divider { std::vector<int> path; bool across = true; float at = 0.0f; mayag::Rect room; };
struct PaneLayout { std::vector<PaneBox> panes; std::vector<Divider> dividers; };
/// A tab's panes in `area`: as sized (every split at its ratio) or as drawn
/// (`shown`: mid-slide). Zoomed: the focused pane alone. Not split: one pane.
PaneLayout pane_layout(const Session& tab, mayag::Rect area, float dpi, bool shown);
/// A pane tree's rooms in `area`, whatever is zoomed (empty tree: none).
PaneLayout tree_layout(const PaneTree& t, mayag::Rect area, float dpi, bool shown);
/// The front tab's panes as drawn, in window coordinates.
PaneLayout window_panes(const Model& m);
/// The divider under window point `p` (an index into window_panes().dividers).
std::optional<std::size_t> divider_at(const Model& m, mayag::Vec2 p);
/// The pane under window point `p`.
std::optional<SessionId> pane_at(const Model& m, mayag::Vec2 p);
/// Where the terminal area starts in the window (the strip above it).
float area_top(const Model& m);
/// Where the focused pane starts in the window, left.
float term_left(const Model& m);
/// Focus pane `id` of tab `t`: it moves into the tab's slot (the tab's
/// other panes and layout go with the slot).
void focus_in_tab(Model& m, std::size_t t, SessionId id);
/// How far either side of a divider the pointer takes it, px.
inline constexpr float kDividerGrab = 4.0f;
/// The front tab's splits slide to their ratios, its panes fade to their focus.
void ease_panes(Model& m, double dt);
bool panes_settled(const Model& m);
/// The pane of the front tab that way from the focused one (sharing the most
/// of that edge; ties: the one level with the cursor).
std::optional<SessionId> neighbour(const Model& m, Dir d);
/// Pane `sid`'s room in its tab, as sized (area coordinates; zoom ignored).
mayag::Rect room_of(const Model& m, SessionId sid);
/// Can pane `sid` give half its room away that way (both halves at least the smallest pane)?
bool fits_split(const Model& m, SessionId sid, bool across);
/// The side a pane sent into `into` goes: its longer one, if it has room there.
Dir auto_side(const Model& m, SessionId into);
/// The `side` half of `r`.
mayag::Rect half_of(mayag::Rect r, Dir side);
/// Where a torn tab dropped at window point `p` would dock: the pane under it
/// and the edge nearest the pointer (the pane cut along its diagonals, so
/// every point picks a side). None off the panes or over a page.
std::optional<Dock> dock_at(const Model& m, mayag::Vec2 p);
/// The drop preview's goal (area coordinates, as drawn): the half the torn tab
/// (or the pane in hand) would take.
std::optional<mayag::Rect> dock_goal(const Model& m);

// ── learning it in the window (src/app/menus.cpp) ──
/// One thing a menu or a toolbar can do: what it is called, the key that does
/// the same (so a click teaches the key), and the message it sends. No
/// message: a rule between groups (`separator`) or a line that only tells.
struct Action {
    std::string label;
    std::string keys;                 ///< the shortcut, in this keyboard's words ("" = none)
    std::optional<msg::Any> act;
    std::string section;              ///< a small header above it
    bool separator = false;
    bool danger = false;
    bool enabled = true;
};
/// The open right-click menu's entries (m.menu): a pane's or a tab's.
std::vector<Action> menu_actions(const Model& m);
/// Arrange mode's toolbar, left to right (sections start groups).
std::vector<Action> arrange_actions(const Model& m);
/// A chord in this keyboard's words: "ctrl+shift+E" on the PC, "⌘⇧E" on the Mac.
/// `pc` names the PC's chord ("ctrl+shift+e"), `mac` the Mac's ("⌘D").
std::string chord(const Model& m, std::string_view pc, std::string_view mac);
/// A tip shown once a run, the first time it applies.
enum class Tip : std::uint32_t { split = 1, tabs = 2 };
/// Show tip `t` as a toast unless it was shown already this run.
void teach(Model& m, Tip t);
/// The id of pane `sid`'s grip (the handle that picks it up).
std::uint64_t grip_id(SessionId sid);
/// A selection drag reached edge column `edge` (0..cols) of view row `row`:
/// a plain drag selects between its anchor's edge and this one; a word/line
/// or block drag extends by cells.
inline void drag_selection(Session& se, int edge, int row) {
    if (se.sel_anchor_edge >= 0) se.term->select_edges(se.sel_anchor_row, se.sel_anchor_edge, se.term->view_to_abs(row), edge);
    else se.term->select_extend(edge, row);
}
/// Bytes to the active pty (snaps the view live, wakes the cursor).
std::optional<App::Msg> send(std::string bytes);

// ── the clipboard, as programs ask for it (src/app/clipboard_ask.cpp) ──
/// A chunk of `se`'s output asked to read or write the clipboard (OSC 52 /
/// 5522): granted, refused or asked about. `front`: its tab is in front.
App::Cmd clipboard_effects(Model& m, Session& se, Effects& fx, bool front);
/// The answer to the clipboard question (0 no, 1 once, 2 always for that tab).
App::Cmd clipboard_answer(Model& m, const Ask& asked, std::size_t action);

}  // namespace hand::detail

namespace hand {
/// Why the model wants frames now, the reasons joined by commas; empty: it
/// does not (src/app/subscribe.cpp, the one place the frame subscription is
/// decided).
std::string frames_wanted_by(const Model& m);
}  // namespace hand

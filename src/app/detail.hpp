#pragma once
// hand::app::detail — what the update/input/view files share: queries over the
// model and small mechanics. Internal: not part of hand's interface.

#include <hand/app.hpp>

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace mayag::dsl { struct SshHost; struct CornerControlsProps; struct FilePaneProps; }

namespace hand::detail {

using mayag::Sink;
using mayag::FontFamily;
using mayag::dsl::SshHost;

inline constexpr float kMinimapRest = 14.0f, kMinimapOpen = 96.0f;

struct Risk { bool flag = false; std::string note; };

/// Where hosts come from: ~/.ssh under the run's home, and hosts.vibe beside hand.vibe.
HostSources host_sources(const Model& m);
/// This step on the wall clock, in seconds (unix): "3h ago".
std::int64_t unix_now(const Model& m);
/// Where the terminal starts (the strip may sit above it or below it).
float term_top(const Model& m);
/// Where the terminal starts across (the file pane may dock on the left).
float term_left(const Model& m);
/// Is window x over the file pane?
bool in_pane(const Model& m, float x);
/// The editor.* settings that live in a file's state (wrap, indent, pairs,
/// completion): applied when it opens, and again when the settings change.
void editor_settings(const Config& c, mayag::dsl::TextEditorState& st);
/// A file editor.autosave may write now: opened, unsaved, not mid-write.
bool autosave_due(const FileDoc& f);
/// editor.autosave "on leave": mark the file in front to be written (it is
/// going to the back, or the window is losing focus); AutoSave writes it.
void autosave_leaving(Model& m);
/// Something in the file pane is still glowing (it changed a moment ago).
bool pane_glowing(const Model& m);
/// Something other than a terminal has the keys: a page tab (settings,
/// hosts), a question, ⌘P, ⌘⇧F -- no cursor of a shell shows or blinks.
inline bool modal_open(const Model& m) {
    return m.settings.open || m.ssh.manager.open || m.dialog.ask.has_value() || m.quick.open || m.search_all.open;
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
/// The file pane, docked right in an undecorated window, holds its top-right corner.
bool pane_holds_corner(const Model& m);
/// The terminal a tab takes its place from: a
/// terminal tab itself; an editor tab, the terminal it was opened from; null
/// for a page tab, or a file whose terminal has closed.
const Session* terminal_of(const Model& m, const Session& se);
/// ...the same, for an update that writes to it (its last_file, say).
Session* terminal_of(Model& m, Session& se);
/// The foreground process of a session's shell, as the last probe found it.
const std::string& fg_process(const Session& se);
/// The machine a tab talks to: the host hand launched it on, else the
/// destination of an `ssh ...` you typed at its shell (the probe watches).
const std::optional<Host>& remote_of(const Session& se);
/// A remote's environment: what hosts.vibe says, else what its name suggests.
HostEnv remote_env(const Model& m, const Host& h);
/// The book as the picker shows it, with live tabs counted per host.
std::vector<SshHost> picker_hosts(const Model& m);
/// The picker's rows: indices into m.ssh.book.hosts, best first.
std::vector<int> picker_rank(const Model& m);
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
/// The width the minimap (scrollbar) owns at the right edge right now (0 = none).
float minimap_w(const Model& m);
/// No strip and no system title bar: the window's buttons float in the corner,
/// just left of the minimap.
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
/// Advance of one terminal cell at `size` px, in the configured family.
float cell_width(const Model& m, float size);
/// The terminal's cell at `size` px: what terminal_view measures and draws
/// (whole device pixels, the face's own baseline and decoration metrics).
mayag::dsl::TermCellMetrics cell_metrics(const Model& m, float size);

// mechanics shared by several update files
/// Run ssh to `h` as `se`'s program (its terminal keeps whatever it shows).
void start_ssh(Model& m, Session& se, const Host& h);
/// Bring tab `i` to the front.
void activate(Model& m, std::size_t i);
/// A selection drag reached edge column `edge` (0..cols) of view row `row`:
/// a plain drag selects between its anchor's edge and this one; a word/line
/// or block drag extends by cells.
inline void drag_selection(Session& se, int edge, int row) {
    if (se.sel_anchor_edge >= 0) se.term->select_edges(se.sel_anchor_row, se.sel_anchor_edge, se.term->view_to_abs(row), edge);
    else se.term->select_extend(edge, row);
}
/// Bytes to the active pty (snaps the view live, wakes the cursor).
std::optional<App::Msg> send(std::string bytes);
/// The file pane's props, from the model (input and view both read them).
mayag::dsl::FilePaneProps pane_props(const Model& m);
/// The sidebar's hosts view's props.
mayag::dsl::HostListProps hosts_props(const Model& m);
/// The sidebar's views, as its switch shows them: Files, Hosts.
std::vector<mayag::dsl::SideTab> side_views();
/// The sidebar has the keyboard in its hosts view / its files view.
inline bool hosts_focused(const Model& m) { return m.pane.open && m.pane.view == PaneModel::View::hosts && m.pane.ui.focused; }
inline bool files_focused(const Model& m) { return m.pane.open && m.pane.view == PaneModel::View::files && m.pane.ui.focused; }

}  // namespace hand::detail

namespace hand {
/// ⌘P's list ranked against its query (src/app/editor.cpp): (file index, hits).
/// Memoised on the model: valid until the next update.
const std::vector<std::pair<int, mayag::dsl::FuzzyMatch>>& quick_open_ranked(const Model& m);
/// Why the model wants frames now, the reasons joined by commas; empty: it
/// does not (src/app/subscribe.cpp, the one place the frame subscription is
/// decided).
std::string frames_wanted_by(const Model& m);
}  // namespace hand

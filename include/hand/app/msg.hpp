#pragma once
// hand::msg — everything that can happen, as a closed tree of sums.
//
//   Msg ─┬─ ShellMsg     Output Exited Spawned SpareReady KeptTabs Probe Probed    a pty spoke
//        ├─ TabMsg       NewTab CloseTab SelectTab StepTab MoveTab TabPress TabDrag TabDragAt TabRelease
//        │               UndoClose ClosedDue PutAway BringBack AwayBack
//        ├─ PaneMsg      SplitPane ClosePane FocusPane FocusDir ResizePane ZoomPane Divider*
//        │               JoinTab MovePane SendPane BringTab BreakPane SwapPane RotatePanes EqualizePanes FlipSplit
//        ├─ ClockMsg     Blink TextBlink PictureFrame Tick Clock ToastExpired HudExpired MapDue
//        ├─ TextMsg      Copy PasteReq Pasted CopyOutput CopyKey OpenUrl HintPick Dropped
//        ├─ SearchMsg    SearchToggle SearchStep SearchKey SearchText
//        ├─ ScrollMsg    ScrollBy ScrollLive ScrollTop ScrollToPrompt ScrollToLine JumpPrompt ClearScrollback
//        ├─ SelectMsg    SelectBegin SelectExtend SelectOutput SelectEnd SelectClear
//        ├─ PointerMsg   ReportPress ReportMotion ReportRelease ReportWheel HoverLink MinimapHover PointerLeft
//        ├─ KeyboardMsg  Typed Swallow ModifierDown FontZoom Compose ComposeEnd Focused Resized
//        ├─ ModeMsg      ToggleCopyMode OpenHints CloseHints HintBackspace HintTyped ToggleArrange
//        ├─ DialogMsg    Answer RememberToggle DialogFocus      the question
//        ├─ WindowMsg    RequestQuit WindowAct Panel ToggleSettings ThemeAct
//        ├─ SshMsg       ToggleHosts Manager ConnectHost Reconnect RetryTick HostsLoaded
//        │               TunnelProbe TunnelScan LinkProbed TabLinkProbe PlaceNews RetryPlace TakeBack TabWanted TabGone BringOpen LentNews TakeHome
//        │               ToggleTabs TabsNav TabsAct KeptNews TabLook TabGlance LinkPlace PlaceLinked
//        │               InstallHand HandInstalled PlaceAsks QuestionAct   the hosts page, ssh tabs
//        └─ Edit         a direct model edit (self-test and shots only)
//
// Each leaf names an intent and carries typed data -- ids are SessionId /
// TabIndex, directions are Step, "already asked" is Confirm, never a bare int
// or bool. jaal routes the tree to update(Model&, Leaf) and refuses to compile
// a leaf nobody handles. A leaf converts implicitly into Msg (the domain
// accepting it is unique), so `return NewTab{};` works everywhere.
//
// Every message crosses threads (a pty reader, a task, the loop), so the
// whole tree is checked Sendable at the bottom of this file.

#include <hand/app/model.hpp>
#include <hand/core/credit.hpp>
#include <hand/core/types.hpp>

#include <mayag/mayag.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace hand::msg {

// ── the shells ─────────────────────────────────────────────────────────────
/// A pty printed something. `credit` is the reader's flow control: the UI
/// gives it back once the bytes are fed, and only then does the next chunk come.
/// `more`: the reader already holds output behind this slice (a flood is
/// ahead of the UI).
struct Output { std::string bytes; SessionId sid = kNoSession; std::optional<mayag::CoOwned<OutputCredit>> credit; bool more = false; };
struct Exited { int code = 0; SessionId sid = kNoSession; };        ///< a pty's program ended
/// A spawn effect finished: the session's pty (empty: it did not start), and
/// whether its shell rewraps its own prompt (fish with hand's integration).
struct Spawned { SessionId sid = kNoSession; std::optional<mayag::CoOwned<Pty>> pty; bool reflow_aware = false;
                 bool kept = false; std::uint64_t origin = 0;   ///< a keeper tab, and the tab offset its first byte here has
                 std::string pack;   ///< a kept tab taken over: the screen it starts from (a toe pack; "": the prelude has it all)
                 std::string place;  ///< it runs at this place (Launch::place had)
                 std::string note; bool resumed = false;   ///< Launch::place not had: why (ssh runs here instead); `resumed`: a tab kept there, taken back (Launch::resume)
                 std::uint64_t kept_tab = 0; std::string kept_address;   ///< the keeper's tab and its address (put away: Session::kept_tab)
                 bool asked = false; std::string refused; };   ///< Launch::ask: a tab taken back from another computer, or why it was not
/// The spare shell the warm effect started (Model::spare): for the next
/// launch of the same program (empty pty: it did not start).
struct SpareReady { std::optional<mayag::CoOwned<Pty>> pty; bool reflow_aware = false; bool kept = false;
                    std::uint64_t kept_tab = 0; std::string kept_address; };
/// A tab the keeper holds that no window shows (tabs.keep): this window opens it.
/// `address`: the keeper holding it ("": this user's; else the one beside
/// an old keeper, kept::beside, or HAND_KEEP_ADDRESS's).
struct KeptTab { std::uint64_t id = 0; std::string title, cwd, program, place, address; };
/// The keeper's free tabs, asked for at start: the last window's, still
/// running. `place`: the free tabs at that place, asked for when a tab there
/// opened (they come back with it: the far machine kept them).
struct KeptTabs { std::vector<KeptTab> tabs; std::string place; std::string layout;   ///< `layout`: the last window's (layout_kept.cpp)
                  bool restarted = false; };                       ///< some come back from disk (a reboot): their screens, a fresh program in each
/// What runs in each tab now (the probe effect read it off the ptys).
/// `remote`: the destination of an `ssh ...` in the foreground; `launched`:
/// ssh is the tab's own program (no shell around it).
struct TabProc { SessionId sid = kNoSession; std::string proc, cwd; std::optional<Host> remote; bool launched = false; };
struct Probe {};                                                   ///< ask the ptys what runs in them
struct Probed { std::vector<TabProc> tabs; };                      ///< ...and they answered (only on a change)
struct ResizeSettle {};                                            ///< a grid size may have held long enough to reach its pty
/// A tab's program opened a synchronized frame (DEC 2026) a while ago and has
/// not closed it: stop holding the last whole frame, draw what is there.
struct FrameDue { SessionId sid = kNoSession; std::uint64_t serial = 0; };
/// Input (or a size for the keeper) is still waiting to go: the pty is flushed
/// again in a moment (`due`: now). One such timer a session.
struct PtyWaits { SessionId sid = kNoSession; bool due = false; };
/// What was typed at a tab on another machine is not echoed yet: time to look
/// at it again (hand/app/ahead.hpp).
struct AheadDue { SessionId sid = kNoSession; };
using ShellMsg = std::variant<Output, Exited, Spawned, SpareReady, KeptTabs, Probe, Probed, ResizeSettle, FrameDue, PtyWaits, AheadDue>;

// ── tabs ───────────────────────────────────────────────────────────────────
struct NewTab {};
/// `ended`: its program left by itself (nothing to hold for an undo).
struct CloseTab { TabIndex tab; Confirm confirm = Confirm::asking; bool ended = false; };
struct SelectTab { TabIndex tab; };
struct StepTab { Step step; };                                     ///< focus the neighbour
struct MoveTab { Step step; };                                     ///< reorder the active tab
struct TabPress { TabIndex tab; };                                 ///< pressed on the strip: select it, start a drag
struct TabDrag { mayag::DragTravel travel; };                     ///< the pressed tab, dragged this far since the press
struct TabDragAt { mayag::Vec2 at; };                              ///< ...the pointer is here now (window): off the strip, it tears
struct TabRelease {};                                              ///< the drag ends (a torn tab docks where it was dropped)
/// The tab closed last comes back as it was (Model::closed): ctrl+shift+r, the toast's undo.
struct UndoClose {};
/// A closed tab's moment to come back is over: its program ends now.
struct ClosedDue { std::uint64_t serial = 0; };
/// A kept pane goes from the window but keeps running in its keeper (here or
/// at its place): ctrl+shift+d. The focused pane of a split, else the tab.
struct PutAway { SessionId sid = kNoSession; };
/// A put-away tab back into the window (Model::away): the menu, ctrl+shift+r.
struct BringBack { std::uint64_t serial = 0; };
/// ...the keeper said whether it still runs, free (fx::away_check).
/// `silent`: the keeper is there but did not answer.
struct AwayBack { KeptTab tab; bool alive = false; bool silent = false; };
/// The window's layout did not reach the keeper (fx::save_layout_live).
struct LayoutUnsaved {};
/// This tab's screen was not sent: the one before it is still on its way (fx::pty_checkpoint_live).
struct ScreenUnsaved { SessionId sid = kNoSession; };
using TabMsg = std::variant<NewTab, CloseTab, SelectTab, StepTab, MoveTab, TabPress, TabDrag, TabDragAt, TabRelease, UndoClose, ClosedDue,
                            PutAway, BringBack, AwayBack, LayoutUnsaved, ScreenUnsaved>;

// ── panes: a tab split into several shells ──────────────────────────────────────────────────────
using Dir = hand::Dir;
struct SplitPane { bool across = true; };                          ///< a new shell beside the focused pane (across) or below it
struct ClosePane { SessionId sid; Confirm confirm = Confirm::asking; bool ended = false; };   ///< one pane (the last one: its tab); `ended`: its program left by itself
struct FocusPane { SessionId sid; };                               ///< a click in another pane
struct FocusDir { Dir dir; };                                      ///< the pane that way
struct ResizePane { Dir dir; };                                    ///< move the nearest divider that way
struct ZoomPane {};                                                ///< the focused pane fills the tab, or back
struct DividerPress { std::size_t divider = 0; };                  ///< pressed on a divider (pane_layout order)
struct DividerDrag { mayag::DragTravel travel; };                 ///< ...dragged this far since
struct DividerRelease {};
// moving shells between tabs and places: every shell keeps running, its
// screen and scrollback intact -- only where it is drawn changes
/// Every pane of the tab holding `tab` moves into another tab, beside pane
/// `into` on its `side` (the tab is gone after; its layout comes along whole).
struct JoinTab { SessionId tab; SessionId into; Dir side = Dir::right; };
/// One pane moves beside pane `into` (in its own tab or another), on its `side`.
struct MovePane { SessionId sid; SessionId into; Dir side = Dir::right; };
/// A pane to tab `to`, beside its focused pane on the longer side; `to` past
/// the last tab: a tab of its own.
struct SendPane { SessionId sid; TabIndex to; };
/// Tab `from` joins the front tab, beside the focused pane (SendPane's inverse).
struct BringTab { TabIndex from; };
/// A pane out of its split, into a tab of its own beside it.
struct BreakPane { SessionId sid; };
struct SwapPane { Dir dir; };                                      ///< the focused pane trades places with the one that way
struct RotatePanes { Step step; };                                 ///< every pane of the tab one place on, in reading order
struct EqualizePanes {};                                           ///< every pane of the tab an equal share
struct FlipSplit {};                                               ///< the focused pane's split turns: side by side <-> stacked
// a pane in the mouse's hand: picked up by its grip (or anywhere in arrange
// mode), dragged, and dropped beside another pane or on the tab strip
struct PaneGrab { SessionId sid; mayag::Vec2 at; };                ///< pressed on pane `sid` (window coordinates)
struct PaneGrabAt { mayag::Vec2 at; };                             ///< ...the pointer is here now
struct PaneDrop {};                                                ///< ...let go: docks, becomes a tab, or (a click) focuses
using PaneMsg = std::variant<SplitPane, ClosePane, FocusPane, FocusDir, ResizePane, ZoomPane, DividerPress, DividerDrag, DividerRelease,
                             JoinTab, MovePane, SendPane, BringTab, BreakPane, SwapPane, RotatePanes, EqualizePanes, FlipSplit,
                             PaneGrab, PaneGrabAt, PaneDrop>;

// ── clocks ─────────────────────────────────────────────────────────────────
struct Blink { std::uint64_t serial = 0; };                         ///< the blink timer armed as `serial` fired
struct TextBlink { std::uint64_t serial = 0; };                     ///< SGR 5/6 text: its phase turns
struct PictureFrame { std::uint64_t serial = 0; };                  ///< an animated picture's next frame is due
struct Tick { double dt = 0.0; };                                  ///< a frame: seconds since the last
struct Clock {};                                                   ///< 1 Hz: live timers, activity
/// The toast numbered `serial` has been up its time (a newer one outlives it).
struct ToastExpired { std::uint64_t serial = 0; };
/// The size HUD numbered `serial` has been up its time.
struct HudExpired { std::uint64_t serial = 0; };
/// A minimap held behind streaming output (detail::pace_minimap) is due: the
/// output stopped, and nothing else would draw the map as it now is.
struct MapDue {};
using ClockMsg = std::variant<Blink, TextBlink, PictureFrame, Tick, Clock, ToastExpired, HudExpired, MapDue>;

// ── text in and out ────────────────────────────────────────────────────────
/// How a hint is used: copied / opened, or typed at the prompt.
enum class HintUse : std::uint8_t { act, insert };
struct Copy {};
struct PasteReq {};
struct Pasted { std::string text; Confirm confirm = Confirm::asking; };
/// The clipboard, by type, for a paste (PasteReq): its text, and what else
/// it holds -- a program with paste events on (DECSET 5522) gets the types.
struct PasteGot { mayag::ClipboardData data; };
/// A program's clipboard read (OSC 52 / 5522, app/clipboard_ask.cpp):
/// answered with `data` (granted), or asked about (`asking`: only the types
/// were read, for the question).
struct ClipboardGot { SessionId sid = kNoSession; ClipAsk ask; mayag::ClipboardData data; bool asking = false; };
struct CopyOutput {};                                              ///< the last command's output to the clipboard
struct CopyKey { mayag::Key key; mayag::Mods mods; std::string text; };   ///< a key in copy mode
struct OpenUrl { std::string url; };
struct HintPick { std::size_t hint = 0; HintUse use = HintUse::act; };
/// Files dragged in from the OS file manager and let go over the window:
/// their paths are typed at the prompt.
struct Dropped { std::vector<std::string> paths; };
using TextMsg = std::variant<Copy, PasteReq, Pasted, PasteGot, ClipboardGot, CopyOutput, CopyKey, OpenUrl, HintPick, Dropped>;

// ── search ─────────────────────────────────────────────────────────────────
struct SearchToggle {};                                            ///< open (seeded with the selection) / close
struct SearchStep { Step step; };                                  ///< previous / next match
struct SearchKey { mayag::Key key; mayag::Mods mods; };            ///< editing the query
struct SearchText { std::string text; };                           ///< typed into the query
using SearchMsg = std::variant<SearchToggle, SearchStep, SearchKey, SearchText>;

// ── the scrollback ─────────────────────────────────────────────────────────
/// Where a jump lands.
struct ScrollBy { float rows = 0.0f; bool now = false; };          ///< + = into history (fractional: trackpads); now: no glide, the finger is the motion
struct ScrollLive {};                                              ///< back to the live screen
struct ScrollTop {};                                               ///< the oldest line kept
struct ScrollToPrompt { std::int64_t prompt_row = 0; };            ///< a command's prompt at the top
/// A history line (0 = oldest) at the top. `follow`: a drag on the
/// scrollbar -- the view tracks the pointer exactly (fractional, no glide);
/// otherwise (a press, a jump) it glides there.
struct ScrollToLine { double line = 0; bool follow = false; };
struct JumpPrompt { Step step; };                                  ///< the previous / next prompt
struct ClearScrollback {};                                         ///< screen and history; the shell redraws
using ScrollMsg = std::variant<ScrollBy, ScrollLive, ScrollTop, ScrollToPrompt, ScrollToLine, JumpPrompt, ClearScrollback>;

// ── the selection (the mouse, with reporting off) ──────────────────────────
/// What a press selects: from a cell (clicks: 1 chars, 2 a word, 3 a line).
enum class SelectShape : std::uint8_t { linear, block };
/// How a selection ends: kept (and maybe copied), or dropped as a mere click.
enum class SelectEnding : std::uint8_t { keep, discard };
struct SelectBegin { int col = 0, row = 0, clicks = 1; mayag::Vec2 at; SelectShape shape = SelectShape::linear; };
/// Extend the selection to a cell. `shift_click` starts a drag from the old
/// selection; otherwise it is a drag in progress (edge: rows/s past an edge).
enum class Extend : std::uint8_t { drag, shift_click };
struct SelectExtend { int col = 0, row = 0; mayag::Vec2 at; float edge = 0.0f; Extend how = Extend::drag; std::string report; int report_col = -1, report_row = -1; };   ///< report: the drag, to a passive app (at that live cell)
struct SelectOutput { std::int64_t first = 0, last = 0; };          ///< a command's whole output, as lines
struct SelectEnd { SelectEnding ending = SelectEnding::keep; std::string report; };   ///< report: the release, to a passive app
struct SelectClear {};
using SelectMsg = std::variant<SelectBegin, SelectExtend, SelectOutput, SelectEnd, SelectClear>;

// ── the pointer: reported to the app, hovering, the minimap ────────────────
/// A press / motion / release already encoded for the pty (xterm mouse
/// reporting). `button` is the xterm button code the press holds.
struct ReportPress { int button = 0; std::string bytes; std::optional<SelectBegin> select; bool paste = false; };   ///< passive (2029): the left press also selects, the middle one pastes
struct ReportMotion { int col = 0, row = 0; std::string bytes; bool take = false; };   ///< take: the app grabbed the mouse mid-press -- the gesture is its now
struct ReportRelease { std::string bytes; };
/// The wheel, to an app that took the mouse (vim, htop) -- or, as arrow
/// keys, to one on the alternate screen (less, man). Rows are fractional: a
/// trackpad's small steps add up (Session::wheel_acc) to whole reports
/// instead of each rounding to none. Never Typed, which snaps the view live
/// (a wheel tick is not typing).
struct ReportWheel { float rows = 0.0f; int col = 0, row = 0; mayag::Mods mods{}; bool keys = false; };
/// url empty: none under the pointer.
struct HoverLink { int col = 0, row = 0; bool armed = false; std::string url; };
struct MinimapHover { bool open = false; std::optional<float> y; };             ///< y: the pointer over it
struct PointerLeft {};                                             ///< left the terminal: hovers end
using PointerMsg = std::variant<ReportPress, ReportMotion, ReportRelease, ReportWheel, HoverLink, MinimapHover, PointerLeft>;

// ── the keyboard: bytes to the shell, held modifiers, composition, focus ───
enum class Modifier : std::uint8_t { ctrl, alt };
enum class Zoom : std::uint8_t { in, out, reset };
struct Typed { std::string bytes; bool paste_key = false; };       ///< to the active pty (snaps the view live); paste_key: ctrl+v / alt+v, a clipboard read may follow
struct Swallow {};                                                 ///< taken, nothing to do (never reaches the shell)
struct ModifierDown { Modifier mod; };
struct FontZoom { Zoom zoom; bool ui = false; };   ///< ctrl +/-/0: the terminal; with shift: the interface
struct Compose { std::string preedit; };                           ///< the input method's text so far
struct ComposeEnd {};
struct Focused { bool focused = false; std::string report; };      ///< report: the focus event for the app (mode 1004)
struct Resized { mayag::Vec2 size; float dpi = 1.0f; std::optional<mayag::Vec2> screen_position; }; ///< DPI and optional outer-frame origin
using KeyboardMsg = std::variant<Typed, Swallow, ModifierDown, FontZoom, Compose, ComposeEnd, Focused, Resized>;

// ── modes over the terminal: copy mode and hints ───────────────────────────
struct ToggleCopyMode {};                                          ///< ctrl+shift+m
struct OpenHints {};                                               ///< ctrl+shift+space
struct CloseHints {};
struct HintBackspace {};
struct HintTyped { std::string typed; };                           ///< the label so far (no match yet)
struct ToggleArrange {};                                           ///< ctrl+shift+a: arrange mode on / off
/// The right-click menu of pane `sid` (MenuModel::Kind::pane: it takes the
/// focus) or of its tab, at window point `at`.
struct MenuOpen { MenuModel::Kind kind = MenuModel::Kind::pane; SessionId sid; mayag::Vec2 at; };
struct MenuPick { std::size_t item = 0; };                         ///< entry `item` of detail::menu_actions
struct MenuClose {};
/// Button `item` of arrange mode's toolbar (detail::arrange_actions).
struct ArrangePick { std::size_t item = 0; };
using ModeMsg = std::variant<ToggleCopyMode, OpenHints, CloseHints, HintBackspace, HintTyped, ToggleArrange, MenuOpen, MenuPick, MenuClose,
                             ArrangePick>;

// ── the dialog ─────────────────────────────────────────────────────────────
/// An answer to the open question. A choice is an index into the dialog's
/// actions (0 is always "cancel"); dismissing is its own case, not "-1".
struct Answer {
    struct Dismiss {};
    struct Choose { std::size_t action = 0; };
    std::variant<Dismiss, Choose> pick;
    [[nodiscard]] static Answer dismiss() { return {Dismiss{}}; }
    [[nodiscard]] static Answer choose(std::size_t i) { return {Choose{i}}; }
};
struct RememberToggle {};                                          ///< the "don't ask again" box
struct DialogFocus { Step step; };                                 ///< tab / arrows between the actions
using DialogMsg = std::variant<Answer, RememberToggle, DialogFocus>;

// ── the window and its settings ────────────────────────────────────────────
struct RequestQuit {};                                             ///< the window's close button
struct WindowAct { mayag::WindowAction::Kind kind; };             ///< move / minimise / maximise (no title bar)
struct Panel { mayag::dsl::SettingsOp op; };                      ///< an interaction in the settings panel
struct ToggleSettings {};                                          ///< ctrl+,
/// A face is in the font stack (LoadFont answered): `role` now shows
/// `family` ("" = not installed). The terminal's role re-measures the cell.
struct FontIn { mayag::FontFamily role = mayag::FontFamily::ui; std::string family; };
/// The settings' Theme page: one thing it was asked to do.
struct ThemeAct {
    enum class Do : std::uint8_t {
        pick,         ///< edit `slot`
        hsv,          ///< the picker moved: the slot becomes okhsv(h, s, v) (`held`: a drag goes on)
        release,      ///< the drag let go
        set,          ///< the slot becomes `rgb`
        follow,       ///< cursor text / selection text: back to following (the paper; the text's own)
        type,         ///< `text` typed into the open field
        erase,        ///< backspace in it
        field,        ///< open field `slot` (1 hex, 2 name); 0 closes it
        commit,       ///< enter: the field's value applied
        revert_slot,  ///< the slot back to the base scheme's
        revert_all,   ///< every colour back to the base scheme's
        fix_contrast, ///< lift text and ANSI colours to a readable contrast, hues kept
        brights,      ///< bright 9..14 from normal 1..6
        duplicate,    ///< a copy of the theme in use, picked
        remove,       ///< delete the theme in use; its base scheme is picked
        undo, redo,
        paste,        ///< read the clipboard for a scheme (then import)
        import,       ///< `text`: a scheme from another terminal (theme::parse_scheme) becomes a theme, picked
        copy,         ///< the theme in use to the clipboard, as hand.vibe writes it
        randomize,    ///< a whole new scheme (theme::generate); `slot` -1 its side as now, 0 dark, 1 light
        from_colour,  ///< a whole new scheme tinted by the colour being edited
    };
    Do            what = Do::pick;
    int           slot = -1;
    std::uint32_t rgb = 0;
    float         h = 0.0f, s = 0.0f, v = 0.0f;   ///< Okhsv
    bool          held = false;
    std::string   text;
};
/// The desktop turned light or dark (or said so first): a scheme pair follows.
struct Desktop { Appearance now = Appearance::unknown; };
using WindowMsg = std::variant<RequestQuit, WindowAct, Panel, ToggleSettings, FontIn, ThemeAct, Desktop>;

// ── ssh: the hosts page and the tabs on other machines ──────────────────────────────
/// Where a connection opens: a tab of its own beside you, typed at the prompt
/// of the tab you came from, or a pane beside the focused one.
enum class Where : std::uint8_t { new_tab, this_tab, split };
struct ToggleHosts {};                                             ///< ctrl+shift+h: the hosts page (a tab like the settings)
struct Manager { mayag::dsl::SshManagerOp op; };                  ///< an interaction in it
/// ssh to `host`. `cwd`: start in that folder there ("" = the login's own).
struct ConnectHost { Host host; Where where = Where::new_tab; std::string cwd; };
/// A dropped ssh tab tries again (kNoSession: the front one, asked for now).
struct Reconnect { SessionId sid = kNoSession; };
struct RetryTick {};                                               ///< dropped tabs: is a scheduled try due?
/// The host book, read fresh; with PuTTY's and MobaXterm's sessions when asked.
struct HostsLoaded { HostBook book; std::optional<std::vector<ImportSource>> imports; };
struct TunnelProbe {};                                             ///< who listens on which port now (the page's tunnels)
struct TunnelScan { std::vector<int> ports; std::vector<std::string> owners; bool known = true; };
/// A host's link: up and its round trip, or why not.
struct LinkProbed { std::string alias; bool up = false; int rtt_ms = -1; std::string error; };
struct TabLinkProbe {};                                            ///< the ssh tab in front: one round trip over its connection
/// How the places this machine's keepers reach are doing (kept::watch_places):
/// every one, on every change -- tabs kept there show it.
struct PlaceNews { std::vector<kept::PlaceNow> list; };
/// A place's link is down: try it again now ("": the front tab's place).
struct RetryPlace { std::string place; };
/// A window on another machine took this pane's tab (PlaceNow::elsewhere):
/// follow it here again, and that window is told. (kNoSession: every such pane.)
/// `type`: what was typed to ask for it (tabs.type_takes), for its program
/// once it is here.
struct TakeBack { SessionId sid = kNoSession; std::string type; };
/// A window on another computer asks for this keeper tab (kept::watch_wanted):
/// whoever shows it lets go, and shows a card in its place. `by`: that
/// computer's name for itself ("": not said).
struct TabWanted { std::string address; std::uint64_t tab = 0; std::string by; };
/// ...one let go of so has ended there.
struct TabGone { std::string address; std::uint64_t tab = 0; };
/// Tabs open in a window at `place` (PlaceNow::open) come to this window:
/// `tab`, or all of them (0).
struct BringOpen { std::string place; std::uint64_t tab = 0; };
/// The tabs of this machine (the keeper at `address`) that only another
/// computer shows now (kept::watch_wanted): they can be had back here.
struct LentNews { std::string address; std::vector<kept::PlaceNow::Open> tabs; };
/// ...one of them (or all: 0) that this window has no pane for, back here.
struct TakeHome { std::string address; std::uint64_t tab = 0; };
/// ctrl+shift+l: the tabs page (a tab like the hosts) -- every tab that
/// runs, on this computer and on the machines it reaches, wherever each is
/// shown; on it: done with it.
struct ToggleTabs {};
/// A key or a click on it: the selection moves `by` rows (`to` >= 0: onto
/// that row), `type` narrows the list (`erase`: a character back, `clear`:
/// all of it), `go` acts on the row -- to the tab, or the tab here; `all`:
/// every tab of the row's machine that is not in this window, here.
struct TabsNav {
    int by = 0;
    int to = -1;
    bool go = false;
    std::string type;
    bool erase = false, clear = false;
    bool all = false;
    bool window = false;   ///< every tab of the row's machine (another one), in a window of their own
    bool hover = false;    ///< `to` is the row the pointer came onto: the list stays where it is scrolled
};
/// The tabs page's list scrolled, the selected row left as it is: by the wheel
/// (`wheel`), a press on its scrollbar `y` down it, or the bar dragged (`drag`).
struct TabsScroll {
    enum class Do : std::uint8_t { wheel, press, drag } what = Do::wheel;
    mayag::Vec2 wheel{};
    float y = 0.0f;
    mayag::DragTravel drag{};
};
/// What is done to tabs from the tabs page, without opening them: to row `row`
/// (a click on it), else to the marked rows, else to the selected one.
///   mark    `mark` +1: marked, and the selection moves on (tab); -1: unmarked, and
///           back (shift+tab); 0: the other way round (a click); 2: all of them, or
///           none when all are; -2: none
///   end     its program is ended wherever it runs -- asked twice: the first arms
///           it (said on the row), the second within moments does it
///   away    a pane of this window goes to the background, running on
///   window  into a new window of their own (taken from the windows that show them)
///   disarm  an armed end lapses (`serial`: the one it was armed with)
/// `all` (end): every tab listed of that row's machine -- of this computer, those
/// in the background: what a window shows is ended one by one, or marked.
struct TabsAct {
    enum class Do : std::uint8_t { mark, end, away, window, disarm };
    Do what = Do::mark;
    int row = -1;
    int mark = 0;
    std::uint64_t serial = 0;
    bool all = false;
};
/// A machine this one has been to, linked again without opening a tab on it:
/// its keeper is reached (ssh), and its tabs are listed on the tabs page.
struct LinkPlace { std::string alias; };
/// ...and let go of, by every name it is linked under: its tabs run on there,
/// and are listed here no more.
struct UnlinkPlace { std::string place; };
/// ...done (`ok`), or why not.
struct PlaceLinked { std::string alias; bool ok = false; std::string why; };
/// A keeper's tabs, as it lists them now (each change): `address` as a
/// tab's Session::kept_address has it.
struct KeptNews { std::string address; std::vector<kept::Row> rows; };
/// The screen of tab `tab` of the keeper at `address`, as it is now (a look:
/// nothing is taken): the tabs page's preview. `pack` empty: none, and `why`.
struct TabLook {
    std::string address;
    std::uint64_t tab = 0;
    int cols = 0, rows = 0;
    std::string pack;   ///< its screen alone (no history), as a toe pack
    std::string why;
};
/// What tab `tab` of the keeper at `address` shows now, in words (a glance:
/// nothing is taken): each row of the tabs page says its tab's last line, and
/// what is typed there finds a tab by what is on its screen. `text`: the
/// screen's lines, top to bottom; `full`: its program owns the whole screen
/// (an editor, htop); `at`: the output it had made by then.
struct TabGlance {
    std::string address;
    std::uint64_t tab = 0;
    std::uint64_t at = 0;
    std::string text;
    bool full = false;
};
/// A host without hand: this machine's hand goes to ~/.local/bin there
/// (same OS and CPU only), so tabs on it can be kept there.
struct InstallHand { std::string alias; };
/// ...done (`ok`), or why not; `what`: the far hand's --version, or the reason.
struct HandInstalled { std::string alias; bool ok = false; std::string what; };
/// ssh asks something on a place's behalf (kept::watch_places): open, or
/// put away (`done`).
struct PlaceAsks { kept::Question q; };
/// The question in front: typed into, answered, put away.
struct QuestionAct {
    enum class Do : std::uint8_t { type, erase, clear, answer, cancel } what = Do::type;
    std::string text;   ///< type: what was typed or pasted
};
using SshMsg = std::variant<ToggleHosts, Manager, ConnectHost, Reconnect, RetryTick, HostsLoaded, TunnelProbe, TunnelScan, LinkProbed,
                            TabLinkProbe, PlaceNews, RetryPlace, TakeBack, TabWanted, TabGone, BringOpen, LentNews, TakeHome, InstallHand, HandInstalled, PlaceAsks, QuestionAct,
                            ToggleTabs, TabsNav, TabsScroll, TabsAct, KeptNews, TabLook, TabGlance, LinkPlace, UnlinkPlace, PlaceLinked>;

// ── the root ───────────────────────────────────────────────────────────────
/// A direct model edit. For the self-test and scripted shots only: the app
/// itself names every change (tests/layering.cmake rejects E{...} in src/app
/// and src/view).
using Edit = mayag::Edit<Model>;
using AnyBase = std::variant<ShellMsg, TabMsg, PaneMsg, ClockMsg, TextMsg, SearchMsg, ScrollMsg, SelectMsg, PointerMsg, KeyboardMsg,
                             ModeMsg, DialogMsg, WindowMsg, SshMsg, Edit>;
/// The message. Derived (not an alias) so it is one nominal type in errors and
/// forward declarations. A leaf converts straight in -- `Any m = NewTab{}` --
/// because std::variant's converting constructor finds the one domain that
/// holds a NewTab; a leaf in two domains would be ambiguous and not compile.
struct Any : AnyBase {
    using AnyBase::AnyBase;
    using AnyBase::operator=;
};

}  // namespace hand::msg

// The proof, at compile time: every message may move between threads (it
// holds nothing the sender can still reach), except Edit, which the Sink keeps
// on the loop (jaal::loop_only). A borrowed pointer, a view or a
// shared_ptr in any leaf fails the build here, naming the culprit.
static_assert(mayag::Postable<hand::msg::Any>, "a hand message holds something borrowed");
// ...and every leaf except the loop-only Edit really is Sendable: a message
// that reaches update() from a reader or a task carries only owned values.
static_assert(!mayag::Sendable<hand::msg::Edit>, "Edit is loop-only: it must never cross threads");
// App::update(Model&, Msg, now) is the seam: it stamps the time, dispatches
// the leaf and drains the ptys' requests -- so jaal hands it the whole Msg.
MAYAG_HANDLED_AS_GROUP(hand::msg::Any);

#pragma once
// hand::App — a terminal: one window, a shell per tab.
//
//   pty ──stream──▶ msg::Output ──▶ Term::feed (toe) ──▶ view: the terminal widget tree
//   keys/text/mouse ──▶ Term::encode_* ──▶ pty
//   ctrl+,  ──▶ the settings, a tab; every edit is live
//
// The program, in jaal's shape: init / update / on / subscribe / view. hand
// owns state and behaviour; every pixel is a mayag widget (src/view only
// composes them).
//
//   include/hand/app/model.hpp   the state      src/app/*.cpp   update + on, by concern
//   include/hand/app/msg.hpp     what happens   src/view/*.cpp  the widget tree

#include <hand/app/model.hpp>
#include <hand/app/msg.hpp>

#include <mayag/mayag.hpp>

#include <optional>
#include <vector>

namespace hand {

struct App {
    using Session = hand::Session;
    using Model = hand::Model;
    using Msg = msg::Any;
    /// `run`: an effect after the step, in order, on mayag's world lane --
    /// never the UI thread (a pty write, a save); `task` (core): one that may
    /// block for long, on the pool.
    using Cmd = mayag::Cmd<Msg, mayag::set_title, mayag::write_clipboard, mayag::read_clipboard, mayag::read_clipboard_data,
                           mayag::write_clipboard_data, mayag::window_action,
                           mayag::load_font, mayag::font_features, mayag::text_look, mayag::text_lcd, mayag::backlog, mayag::upload_image, mayag::release_image, mayag::world>;
    using Sub = mayag::Sub<Msg>;
    /// update is handed the step's time (jaal reads the clock, never hand).
    using Clock = mayag::SteadyClock;
    using Time = Clock::time_point;
    // every leaf message under its own name (App::NewTab{} reads well at call sites)
    using Output = msg::Output;         using Exited = msg::Exited;
    using NewTab = msg::NewTab;         using CloseTab = msg::CloseTab;     using SelectTab = msg::SelectTab;
    using StepTab = msg::StepTab;       using MoveTab = msg::MoveTab;
    using Blink = msg::Blink;           using Tick = msg::Tick;             using Second = msg::Clock;
    using TextBlink = msg::TextBlink;   using PictureFrame = msg::PictureFrame;
    using ToastExpired = msg::ToastExpired; using HudExpired = msg::HudExpired; using MapDue = msg::MapDue;
    using Copy = msg::Copy;             using PasteReq = msg::PasteReq;     using Pasted = msg::Pasted;
    using PasteGot = msg::PasteGot;     using ClipboardGot = msg::ClipboardGot;
    using CopyOutput = msg::CopyOutput; using CopyKey = msg::CopyKey;       using OpenUrl = msg::OpenUrl;
    using HintPick = msg::HintPick;     using HintUse = msg::HintUse;
    using SearchToggle = msg::SearchToggle; using SearchStep = msg::SearchStep;
    using SearchKey = msg::SearchKey;   using SearchText = msg::SearchText;
    using ScrollBy = msg::ScrollBy;     using ScrollLive = msg::ScrollLive; using ScrollTop = msg::ScrollTop;
    using ScrollToPrompt = msg::ScrollToPrompt; using ScrollToLine = msg::ScrollToLine;
    using JumpPrompt = msg::JumpPrompt; using ClearScrollback = msg::ClearScrollback;
    using SelectBegin = msg::SelectBegin; using SelectExtend = msg::SelectExtend; using SelectOutput = msg::SelectOutput;
    using SelectEnd = msg::SelectEnd;   using SelectClear = msg::SelectClear;
    using SelectShape = msg::SelectShape; using SelectEnding = msg::SelectEnding; using Extend = msg::Extend;
    using ReportPress = msg::ReportPress; using ReportMotion = msg::ReportMotion; using ReportRelease = msg::ReportRelease;
    using ReportWheel = msg::ReportWheel;
    using HoverLink = msg::HoverLink;   using MinimapHover = msg::MinimapHover; using PointerLeft = msg::PointerLeft;
    using Typed = msg::Typed;           using Swallow = msg::Swallow;       using ModifierDown = msg::ModifierDown;
    using FontZoom = msg::FontZoom;     using Compose = msg::Compose;       using ComposeEnd = msg::ComposeEnd;
    using Focused = msg::Focused;       using Resized = msg::Resized;
    using Modifier = msg::Modifier;     using Zoom = msg::Zoom;
    using ToggleCopyMode = msg::ToggleCopyMode; using OpenHints = msg::OpenHints; using CloseHints = msg::CloseHints;
    using HintBackspace = msg::HintBackspace; using HintTyped = msg::HintTyped;
    using TabPress = msg::TabPress;     using TabDrag = msg::TabDrag;       using TabRelease = msg::TabRelease;
    using TabDragAt = msg::TabDragAt; using UndoClose = msg::UndoClose; using ClosedDue = msg::ClosedDue;
    using PutAway = msg::PutAway;     using BringBack = msg::BringBack;   using AwayBack = msg::AwayBack;
    using LayoutUnsaved = msg::LayoutUnsaved;
    using ScreenUnsaved = msg::ScreenUnsaved;
    using DialogFocus = msg::DialogFocus;
    using Answer = msg::Answer;         using RememberToggle = msg::RememberToggle;
    using RequestQuit = msg::RequestQuit; using WindowAct = msg::WindowAct;
    using Panel = msg::Panel;           using ToggleSettings = msg::ToggleSettings;  using FontIn = msg::FontIn;
    using ThemeAct = msg::ThemeAct;     using Desktop = msg::Desktop;
    using Dropped = msg::Dropped;
    using Spawned = msg::Spawned;       using Probe = msg::Probe;           using Probed = msg::Probed;
    using SpareReady = msg::SpareReady;
    using KeptTabs = msg::KeptTabs;
    using ResizeSettle = msg::ResizeSettle;
    using FrameDue = msg::FrameDue;     using PtyWaits = msg::PtyWaits;
    using AheadDue = msg::AheadDue;
    using SplitPane = msg::SplitPane;   using ClosePane = msg::ClosePane;   using FocusPane = msg::FocusPane;
    using FocusDir = msg::FocusDir;     using ResizePane = msg::ResizePane; using ZoomPane = msg::ZoomPane;
    using DividerPress = msg::DividerPress; using DividerDrag = msg::DividerDrag; using DividerRelease = msg::DividerRelease;
    using Dir = msg::Dir;
    using JoinTab = msg::JoinTab;       using MovePane = msg::MovePane;     using SendPane = msg::SendPane;
    using BringTab = msg::BringTab;     using BreakPane = msg::BreakPane;   using SwapPane = msg::SwapPane;
    using RotatePanes = msg::RotatePanes; using EqualizePanes = msg::EqualizePanes; using FlipSplit = msg::FlipSplit;
    using ToggleArrange = msg::ToggleArrange;
    using PaneGrab = msg::PaneGrab;     using PaneGrabAt = msg::PaneGrabAt; using PaneDrop = msg::PaneDrop;
    using MenuOpen = msg::MenuOpen;     using MenuPick = msg::MenuPick;     using MenuClose = msg::MenuClose;
    using ArrangePick = msg::ArrangePick;
    using Where = msg::Where;           using ToggleHosts = msg::ToggleHosts; using Manager = msg::Manager;
    using ConnectHost = msg::ConnectHost; using Reconnect = msg::Reconnect; using RetryTick = msg::RetryTick;
    using HostsLoaded = msg::HostsLoaded; using TunnelProbe = msg::TunnelProbe; using TunnelScan = msg::TunnelScan;
    using LinkProbed = msg::LinkProbed; using TabLinkProbe = msg::TabLinkProbe;
    using PlaceNews = msg::PlaceNews; using RetryPlace = msg::RetryPlace; using TakeBack = msg::TakeBack;
    using TabWanted = msg::TabWanted; using TabGone = msg::TabGone; using BringOpen = msg::BringOpen;
    using LentNews = msg::LentNews; using TakeHome = msg::TakeHome;
    using ToggleTabs = msg::ToggleTabs; using TabsNav = msg::TabsNav; using TabsAct = msg::TabsAct; using KeptNews = msg::KeptNews; using TabLook = msg::TabLook; using TabGlance = msg::TabGlance;
    using TabsScroll = msg::TabsScroll; using LinkPlace = msg::LinkPlace; using UnlinkPlace = msg::UnlinkPlace; using PlaceLinked = msg::PlaceLinked;
    using InstallHand = msg::InstallHand; using HandInstalled = msg::HandInstalled;
    using PlaceAsks = msg::PlaceAsks; using QuestionAct = msg::QuestionAct;

    /// What a run starts with (Elm's flags): the configuration main loaded
    /// and the fonts mayag loaded, and the world it started in. Data in,
    /// never a global.
    struct Flags {
        Config                                  config;
        std::shared_ptr<const mayag::typo::FontStack> fonts;   ///< null: measure with a nominal 0.6 em cell
        Env                                     env;
    };
    static Cmd init(Model& m, const Flags& f);

    /// THE seam (Msg is handled as one group): stamp the step's time into the
    /// model, dispatch to the leaf's update, then drain what the step asked of
    /// the ptys (input, launches, sizes) into effects. Every handler below is
    /// therefore a pure function of (Model, leaf).
    static Cmd update(Model& m, Msg msg, Time now);
    /// The same, for a caller with no clock (scripted edits in the self-test):
    /// the model's own time stands.
    static Cmd step(Model& m, Msg msg);

    // ── update: one overload per leaf, grouped by domain (jaal checks every leaf is here) ──
    // ShellMsg (src/app/session.cpp)
    static Cmd update(Model& m, Output o);
    static Cmd update(Model& m, Exited e);
    static Cmd update(Model& m, Spawned s);
    static Cmd update(Model& m, SpareReady s);
    static Cmd update(Model& m, KeptTabs k);
    static Cmd update(Model& m, Probe);
    static Cmd update(Model& m, Probed p);
    static Cmd update(Model& m, ResizeSettle);
    static Cmd update(Model& m, FrameDue d);
    static Cmd update(Model& m, PtyWaits w);
    static Cmd update(Model& m, AheadDue d);
    // ClockMsg (src/app/session.cpp)
    static Cmd update(Model& m, Blink);
    static Cmd update(Model& m, TextBlink);
    static Cmd update(Model& m, PictureFrame);
    /// Inline pictures to the GPU: every tab's placed images uploaded as
    /// they change, released when nothing places them (the update seam).
    static Cmd sync_pictures(Model& m);
    static Cmd update(Model& m, Tick t);
    static Cmd update(Model& m, Second);
    static Cmd update(Model& m, ToastExpired e);
    static Cmd update(Model& m, HudExpired e);
    static Cmd update(Model& m, MapDue);
    // DialogMsg (src/app/dialog.cpp)
    static Cmd update(Model& m, Answer a);
    static Cmd update(Model& m, RememberToggle);
    static Cmd update(Model& m, DialogFocus f);
    // WindowMsg (src/app/dialog.cpp, src/app/settings.cpp)
    static Cmd update(Model& m, RequestQuit);
    static Cmd update(Model&, WindowAct w) { return mayag::WindowAction{.kind = w.kind}; }
    static Cmd update(Model& m, Panel p);
    static Cmd update(Model& m, ThemeAct a);
    static Cmd update(Model& m, Desktop d);
    static Cmd update(Model& m, ToggleSettings);
    static Cmd update(Model& m, FontIn f);
    // TabMsg (src/app/tabs.cpp)
    static Cmd update(Model& m, NewTab);
    static Cmd update(Model& m, CloseTab c);
    static Cmd update(Model& m, SelectTab s);
    static Cmd update(Model& m, StepTab s);
    static Cmd update(Model& m, MoveTab s);
    static Cmd update(Model& m, TabPress p);
    static Cmd update(Model& m, TabDrag d);
    static Cmd update(Model& m, TabDragAt d);
    static Cmd update(Model& m, TabRelease);
    static Cmd update(Model& m, UndoClose);
    static Cmd update(Model& m, ClosedDue d);
    static Cmd update(Model& m, PutAway p);
    static Cmd update(Model& m, BringBack b);
    static Cmd update(Model& m, AwayBack a);
    static Cmd update(Model& m, LayoutUnsaved);
    static Cmd update(Model& m, ScreenUnsaved);
    // PaneMsg (src/app/panes.cpp)
    static Cmd update(Model& m, SplitPane s);
    static Cmd update(Model& m, ClosePane c);
    static Cmd update(Model& m, FocusPane f);
    static Cmd update(Model& m, FocusDir f);
    static Cmd update(Model& m, ResizePane r);
    static Cmd update(Model& m, ZoomPane);
    static Cmd update(Model& m, DividerPress p);
    static Cmd update(Model& m, DividerDrag d);
    static Cmd update(Model& m, DividerRelease);
    static Cmd update(Model& m, JoinTab j);
    static Cmd update(Model& m, MovePane p);
    static Cmd update(Model& m, SendPane s);
    static Cmd update(Model& m, BringTab b);
    static Cmd update(Model& m, BreakPane b);
    static Cmd update(Model& m, SwapPane s);
    static Cmd update(Model& m, RotatePanes r);
    static Cmd update(Model& m, EqualizePanes);
    static Cmd update(Model& m, FlipSplit);
    static Cmd update(Model& m, PaneGrab g);
    static Cmd update(Model& m, PaneGrabAt g);
    static Cmd update(Model& m, PaneDrop);
    // TextMsg, SearchMsg (src/app/clipboard.cpp)
    static Cmd update(Model& m, Copy);
    static Cmd update(Model& m, PasteReq);
    static Cmd update(Model& m, Pasted p);
    static Cmd update(Model& m, PasteGot g);
    static Cmd update(Model& m, ClipboardGot g);
    static Cmd update(Model& m, CopyOutput);
    static Cmd update(Model& m, CopyKey k);
    static Cmd update(Model& m, OpenUrl u);
    static Cmd update(Model& m, HintPick h);
    static Cmd update(Model& m, Dropped d);
    static Cmd update(Model& m, SearchToggle);
    static Cmd update(Model& m, SearchStep s);
    static Cmd update(Model& m, SearchKey k);
    static Cmd update(Model& m, SearchText t);
    // ScrollMsg (src/app/scroll.cpp)
    static Cmd update(Model& m, ScrollBy s);
    static Cmd update(Model& m, ScrollLive);
    static Cmd update(Model& m, ScrollTop);
    static Cmd update(Model& m, ScrollToPrompt s);
    static Cmd update(Model& m, ScrollToLine s);
    static Cmd update(Model& m, JumpPrompt j);
    static Cmd update(Model& m, ClearScrollback);
    // SelectMsg, PointerMsg (src/app/pointer.cpp)
    static Cmd update(Model& m, SelectBegin s);
    static Cmd update(Model& m, SelectExtend s);
    static Cmd update(Model& m, SelectOutput s);
    static Cmd update(Model& m, SelectEnd s);
    static Cmd update(Model& m, SelectClear);
    static Cmd update(Model& m, ReportPress r);
    static Cmd update(Model& m, ReportMotion r);
    static Cmd update(Model& m, ReportRelease r);
    static Cmd update(Model& m, ReportWheel r);
    static Cmd update(Model& m, HoverLink h);
    static Cmd update(Model& m, MinimapHover h);
    static Cmd update(Model& m, PointerLeft);
    // KeyboardMsg (src/app/keyboard.cpp)
    static Cmd update(Model& m, Typed t);
    static Cmd update(Model&, Swallow) { return {}; }
    static Cmd update(Model& m, ModifierDown d);
    static Cmd update(Model& m, FontZoom z);
    static Cmd update(Model& m, Compose c);
    static Cmd update(Model& m, ComposeEnd);
    static Cmd update(Model& m, Focused f);
    static Cmd update(Model& m, Resized r);
    // ModeMsg (src/app/modes.cpp; MenuOpen/Pick/Close and ArrangePick: src/app/menus.cpp)
    static Cmd update(Model& m, ToggleCopyMode);
    static Cmd update(Model& m, OpenHints);
    static Cmd update(Model& m, CloseHints);
    static Cmd update(Model& m, HintBackspace);
    static Cmd update(Model& m, HintTyped h);
    static Cmd update(Model& m, ToggleArrange);
    static Cmd update(Model& m, MenuOpen o);
    static Cmd update(Model& m, MenuPick p);
    static Cmd update(Model& m, MenuClose);
    static Cmd update(Model& m, ArrangePick p);
    // SshMsg (src/app/ssh.cpp)
    static Cmd update(Model& m, ToggleHosts);
    static Cmd update(Model& m, Manager p);
    static Cmd update(Model& m, ConnectHost c);
    static Cmd update(Model& m, Reconnect r);
    static Cmd update(Model& m, RetryTick);
    static Cmd update(Model& m, HostsLoaded h);
    static Cmd update(Model& m, TunnelProbe);
    static Cmd update(Model& m, TunnelScan s);
    static Cmd update(Model& m, LinkProbed p);
    static Cmd update(Model& m, TabLinkProbe);
    static Cmd update(Model& m, PlaceNews n);
    static Cmd update(Model& m, RetryPlace r);
    static Cmd update(Model& m, TakeBack t);
    static Cmd update(Model& m, TabWanted w);
    static Cmd update(Model& m, TabGone g);
    static Cmd update(Model& m, BringOpen b);
    static Cmd update(Model& m, LentNews n);
    static Cmd update(Model& m, TakeHome h);
    // the tabs page (src/app/tabs_page.cpp)
    static Cmd update(Model& m, ToggleTabs);
    static Cmd update(Model& m, TabsNav n);
    static Cmd update(Model& m, TabsScroll s);
    static Cmd update(Model& m, TabsAct a);
    static Cmd update(Model& m, KeptNews n);
    static Cmd update(Model& m, TabLook l);
    static Cmd update(Model& m, TabGlance g);
    static Cmd update(Model& m, LinkPlace l);
    static Cmd update(Model& m, UnlinkPlace u);
    static Cmd update(Model& m, PlaceLinked d);
    static Cmd update(Model& m, InstallHand i);
    static Cmd update(Model& m, HandInstalled h);
    static Cmd update(Model& m, PlaceAsks a);
    static Cmd update(Model& m, QuestionAct a);
    // Edit: a direct model edit (the self-test and scripted shots only)
    static Cmd update(Model& m, msg::Edit e) { e(m); settle_scroll(m); return {}; }

    // src/app/input_{keys,pointer,widgets}.cpp: window input -> messages (pure: decide, never change)
    static std::optional<Msg> on(const Model& m, const mayag::KeyEvent& k);
    static std::optional<Msg> on(const Model& m, const mayag::KeyUpEvent& k);
    static std::optional<Msg> on(const Model& m, const mayag::TextEvent& t);
    static std::optional<Msg> on(const Model& m, const mayag::ComposeEvent& c);
    static std::optional<Msg> on(const Model& m, const mayag::ComposeEndEvent&);
    static std::optional<Msg> on(const Model& m, const mayag::ScrollEvent& s_win);
    static std::optional<Msg> on(const Model& m, const mayag::ResizeEvent& r);
    static std::optional<Msg> on(const Model& m, const mayag::FocusEvent& f);
    static std::optional<Msg> on(const Model& m, const mayag::MouseDown& e_win);
    static std::optional<Msg> on(const Model& m, const mayag::MouseMove& e_win);
    static std::optional<Msg> on(const Model& m, const mayag::MouseUp& e_win);
    static std::optional<Msg> on(const Model& m, const mayag::Clicked& c);
    static std::optional<Msg> on(const Model& m, const mayag::Left& l);
    static std::optional<Msg> on(const Model& m, const mayag::Entered& e);
    static std::optional<Msg> on(const Model&, const mayag::CloseRequest&) { return RequestQuit{}; }
    static std::optional<Msg> on(const Model& m, const mayag::DropEvent& d);
    static std::optional<Msg> on(const Model& m, const mayag::Pressed& p);
    static std::optional<Msg> on(const Model& m, const mayag::Dragged& d);
    static std::optional<Msg> on(const Model& m, const mayag::Released& r);
    static Sub subscribe(const Model& m);
    /// subscribe()'s timers and streams: everything but the frame clock.
    static void subscribe_rest(const Model& m, std::vector<Sub>& s);

    // src/view/*.cpp: the widget tree
    static mayag::Theme theme(const Model& m);
    static mayag::Node view(const Model& m);

    // src/app/session.cpp: shared mechanics
    /// A new session asking for a shell (in `cwd`, "" = the current one); the
    /// drain after this step starts it.
    static Session spawn_session(Model& m, const std::string& cwd);
    /// A session running ssh to `h` (no shell around it), in folder `cwd`
    /// there ("" = the login's own).
    static Session spawn_ssh(Model& m, const Host& h, const std::string& cwd = {});
    /// A new session to stand beside `from` (a new tab, a split): another
    /// shell where it is -- on its machine too, for an ssh tab (ssh.follow).
    static Session spawn_like(Model& m, const Session& from);
    /// Size the grid to what the window holds (the drain tells the ptys).
    static void fit(Model& m);
    /// The most cells one interactive frame may re-wrap. toe re-wraps only
    /// the screen (history is logical lines), so a resize stays far under it
    /// at any scrollback size; `hand --drag` (ctest resize_drag) holds every frame to it.
    static constexpr std::uint64_t kFrameReflowCells = 300'000;
    /// What the step asked of the ptys, as effects: launches, sizes, input.
    static Cmd drain(Model& m);
    /// Ask the ptys what runs in them, in a moment (at most one pending).
    static Cmd probe_soon(Model& m);
    /// Smooth scrollback. scroll_by: move the goal by `rows` (+ = into
    /// history); `now` lands there this frame (a trackpad: the finger is the
    /// motion, a glide on top of it only lags). settle_scroll: anything that
    /// moved toe's view directly (typing, prompt jumps, search, the minimap)
    /// becomes the new goal and is animated to instead of jumped to.
    static void scroll_by(Model& m, float rows, bool now = false);
    static void settle_scroll(Model& m);
    /// Bring the terminal in line with m.cfg after an edit.
    static void apply(Model& m, const Config& before);
    /// Load what the fonts now need (src/app/settings.cpp): the chosen
    /// terminal and interface faces when they changed, and the typeface
    /// menu's rows on screen into preview roles.
    static Cmd sync_fonts(Model& m, const Config& before, bool settled = false);
    static Cmd sync_font_previews(Model& m);
    static void rebuild_previews(Model& m);
};

}  // namespace hand

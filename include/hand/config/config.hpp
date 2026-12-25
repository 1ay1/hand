#pragma once
// hand::Config — everything configurable, and the one table describing it.
//
// Every setting is a row in src/config/settings.cpp: section, key, hint, kind,
// range, and a get/set pair over Config. That single table generates the
// settings panel (mayag settings_panel), reads and writes ~/.config/hand/
// hand.vibe, and validates input. Adding a setting is adding a row.

#include <hand/core/appearance.hpp>
#include <hand/core/palette.hpp>

#include <mayag/widget/settings_panel.hpp>
#include <mayag/widget/tab_strip.hpp>
#include <mayag/widget/terminal/cursor_fx.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hand {

// ── typeface roles: where each face lives in the font stack ────────────────
// The menus offer EVERY family installed (mayag's font database lists them,
// no file opened). Faces are loaded on demand into mayag custom roles
// (LoadFont, off the UI thread): the chosen terminal face and the chosen
// interface face each have a role of their own, and the menu's rows borrow
// a small ring of preview roles for the families on screen as it scrolls.
inline constexpr mayag::FontFamily kTermRole = mayag::custom_family(0);
inline constexpr mayag::FontFamily kUiRole   = mayag::custom_family(1);
inline constexpr std::size_t kPreviewRoles = mayag::custom_family_count - 2;
[[nodiscard]] constexpr mayag::FontFamily preview_role(std::size_t i) noexcept { return mayag::custom_family(2 + i % kPreviewRoles); }
static_assert(kPreviewRoles >= 16, "a menu screen of previews, and a row either side");

// What the widgets already name, hand uses as is: one type per idea.
using CursorAnim = mayag::dsl::CursorMotion;
using CursorFx   = mayag::dsl::CursorFx;
using TabStyle   = mayag::dsl::TabStripStyle;
using TabAnim    = mayag::dsl::TabMotion;
using TabClose   = mayag::dsl::TabClose;
namespace motion = mayag::dsl::cursor_fx;   ///< cursor physics and particle effects

enum class CursorShape : std::uint8_t { block, beam, underline };
enum class BlinkStyle : std::uint8_t { hard, fade, breathe };
enum class TabTitle : std::uint8_t { smart, folder, program, shell, folder_program };   ///< what a tab is named after
/// When a paste asks first.
enum class PasteConfirm : std::uint8_t { never, risky, multiline, unbracketed };
/// A program reading the clipboard (OSC 52 / 5522).
enum class ClipboardRead : std::uint8_t { ask, allow, never };
/// When closing a tab / the window asks first.
enum class CloseConfirm : std::uint8_t { never, running, always };

/// A theme of the user's own: every colour, and the scheme it began from.
struct UserTheme {
    std::string name;
    std::string base;   ///< the catalogue scheme it was made from ("" = none)
    Palette     pal;
    friend bool operator==(const UserTheme&, const UserTheme&) = default;
};

/// The last normal Windows window bounds. Position is the outer frame's
/// virtual-screen origin in physical pixels; size is the client area in
/// logical pixels. This is persisted, but deliberately not a settings row.
struct WindowGeometry {
    int   x = 0;
    int   y = 0;
    float width = 960.0f;
    float height = 600.0f;
    friend bool operator==(const WindowGeometry&, const WindowGeometry&) = default;
};

struct Config {
    // font
    int   font_family = 0;          ///< index into `fonts`
    /// The families a terminal can use, found on this machine: every
    /// fixed-pitch family installed, then hand's preferred ones that are
    /// (by name), then the rest. The choices for font.family. Filled at start
    /// from mayag's font database; never saved.
    std::vector<std::string> fonts;
    /// font.family as hand.vibe names it, read before the fonts are known;
    /// matched against `fonts` at start (resolve_font_family). Never saved.
    std::string font_family_wanted;
    /// The face the chrome is set in (tabs, settings, dialogs):
    /// an index into `ui_fonts`, every family installed.
    int   ui_font = 0;
    std::vector<std::string> ui_fonts;     ///< filled at start, never saved
    std::string ui_font_wanted;            ///< font.ui as hand.vibe names it (resolved at start)
    /// The typeface menu's rows on screen, each in preview_role(slot): which
    /// option of which menu the slot shows, once its face is loaded. Owned
    /// by App::sync_font_previews; never saved.
    struct Preview { bool mono = true; std::size_t index = 0; };
    std::vector<Preview> previews;
    float ui_font_size = 12.5f;            ///< chrome text size, px
    float font_size = 13.0f;
    bool  ui_follows = false;              ///< the interface scales with the terminal's zoom (ctrl +/-)
    float line_height = 1.2f;
    /// font.cell_width: the cell as a multiple of the face's advance (kitty's
    /// modify_font cell_width, Ghostty's adjust-cell-width); glyphs centred.
    float cell_width = 1.0f;
    /// font.ligatures: the face's programming ligatures (-> != === as one
    /// sign) in the terminal; each still sits on the cells of its characters.
    bool  font_ligatures = true;
    /// font.look: how glyphs are drawn. 0 macOS weight (drawn the same on
    /// every platform); 1 the thinner FreeType look (the default): exact
    /// outlines and light vertical hinting.
    int   font_look = 1;
    /// font.antialias: 0 greyscale (one coverage per pixel), 1 or 2 subpixel
    /// (LCD) for an RGB or BGR stripe: one coverage per colour channel, three
    /// times the horizontal detail on a display that has the stripe. Off
    /// wherever it would fringe or cannot be blended: a translucent window,
    /// and any renderer without per-channel blending.
    int   font_antialias = 0;
    /// The mode that is actually drawn (font.antialias, but never over a
    /// translucent window, whose backdrop the stripe would colour).
    [[nodiscard]] int lcd_mode() const noexcept { return opacity >= 0.999f ? font_antialias : 0; }
    /// font.features: OpenType features for the terminal's face, as kitty and
    /// Ghostty take them ("ss01 cv05=2 zero -calt"). Only in hand.vibe.
    std::string font_features;
    /// font.fallback: families the terminal tries, in order, for glyphs its
    /// face lacks, before the system's chain ("Symbols Nerd Font Mono, Noto
    /// Sans CJK JP"). Only in hand.vibe.
    std::string font_fallback;
    // colors
    int   scheme = -1;              ///< index into the catalogue, then the user's themes; -1 = default (Aztec Sunset)
    /// The user's own themes (hand.vibe: themes { "Name" { ... } }), made
    /// in the settings' Theme page. scheme >= the catalogue's size picks one.
    std::vector<UserTheme> themes;
    /// colors.pair: a second scheme for the desktop's other side -- a light
    /// one to a dark scheme, or a dark one to a light -- that hand switches
    /// to and back as the desktop turns (appearance.hpp). -1 = none.
    int   scheme_pair = -1;
    /// The desktop's light / dark now: watched while a pair is set. Never saved.
    Appearance desktop = Appearance::unknown;
    bool  bold_is_bright = true;
    float min_contrast = 1.0f;      ///< every glyph at least this contrast on its background (1 = the scheme as is)
    /// Faint (SGR 2) text: how much of it shows over its background, 0.2..1
    /// (kitty's dim_opacity, Ghostty's faint-opacity), mixed in Oklab.
    float faint = 0.6f;
    /// Text in a palette colour on a palette ground it vanishes into (the
    /// same slot as both, under 2:1) is lifted to readable (3:1), hue kept;
    /// true colours are never touched (Windows Terminal's
    /// adjustIndistinguishableColors). A TUI's grey label on a grey chip.
    bool  distinguish = true;
    float dim_unfocused = 0.0f;
    // cursor
    CursorShape cursor = CursorShape::block;
    bool  cursor_blink = true;
    float blink_ms = 500.0f;
    // motion
    CursorAnim cursor_anim = CursorAnim::smear;   ///< how the cursor travels; smear = kitty: at its cell, the trail travels
    CursorFx   cursor_fx = CursorFx::none;        ///< a little show at the cursor as you type
    BlinkStyle blink_style = BlinkStyle::fade;
    float      motion_speed = 1.0f;               ///< scales every animation's clock
    float      cursor_trail = 2.1f;               ///< trail length: scales kitty's decay (0.1 s lead, 0.4 s tail); 0 = none
    bool  cursor_glow = false;
    bool  motion = true;            ///< fades and slides: cursor blink, panels, new lines       ///< a soft light under the cursor
    // window
    float padding = 8.0f;
    bool  extend = true;            ///< a full-screen program's bars and panels run on through the padding to the edges
    float opacity = 0.68f;
    float blur = 28.0f;             ///< what shows through a translucent window, blurred, px (the compositor's)
    float sheen = 0.7f;             ///< glossy light: a soft glow from the top of the window, and a bright rim
    float roundness = 0.0f;         ///< every corner radius (panels, menus, tabs, controls, the window's own); 0 = square
    std::optional<WindowGeometry> window_geometry; ///< last normal Windows window bounds; not a setting
    /// window.look: the presets over opacity, blur and sheen (solid, glass,
    /// frosted, clear); which one the three match now, else `custom` (the
    /// last). Derived, never stored on its own.
    [[nodiscard]] int look() const noexcept;
    void set_look(int preset) noexcept;
    static std::span<const std::string_view> look_names() noexcept;
    /// An undecorated window's corner radius (window.roundness; the system
    /// rounds a decorated one).
    [[nodiscard]] float window_radius() const noexcept { return decorations ? 0.0f : 10.0f * std::clamp(roundness, 0.0f, 2.5f); }
    // scrollback
    float scrollback = 10000.0f;
    float scroll_lines = 3.0f;
    bool  minimap = true;
    bool  smooth_scroll = true;     ///< glide through history, pixel by pixel
    float live_tail = 4.0f;         ///< rows of live output kept at the bottom while scrolled back (0 = off)
    bool  peek = true;              ///< hovering the minimap previews the command and lines there
    // the minimap: scrollback.minimap_* (src/config/settings.cpp)
    int   minimap_open = 0;         ///< 0 on hover, 1 always (the grid gives it room), 2 never (a slim scrollbar)
    float minimap_width = 96.0f;    ///< open, px
    float minimap_rest = 14.0f;     ///< at rest, px: the strip the grid gives up
    bool  minimap_text = true;      ///< the history's own text in its colours (off: marks only)
    bool  minimap_status = true;    ///< a stripe per command: green ok, red failed, blue running
    bool  minimap_prompts = true;   ///< a line at each prompt, open
    bool  minimap_matches = true;   ///< search hits on the right edge
    float minimap_shade = 0.38f;    ///< open: dims the history outside the view, 0..0.8
    float minimap_opacity = 0.97f;  ///< open: its background over the terminal
    // shell
    bool  shell_integration = true; ///< inject OSC 133/7 into fish/zsh/bash
    bool  shell_marks = true;       ///< prompt marks in the gutter
    float notify_after = 10.0f;     ///< seconds; notify when a longer command ends unfocused (0 = off)
    // behaviour
    bool  tabs_always = false;      ///< show the tab strip with one tab too (else: from the second)
    bool  tabs_new_end = false;     ///< a new tab opens at the end of the strip (off: right after the current one)
    bool  tabs_keep = true;         ///< tabs live in the keeper (`hand keep`): they outlive the window
    bool  tabs_mirror = true;       ///< a tab another window or computer shows is followed live here (off: a still of it as it left)
    bool  tabs_type_takes = true;   ///< typing in such a tab takes it back, and what was typed goes to it (off: enter takes it back, nothing typed reaches it)
    bool  tabs_glance = true;       ///< the tabs page's rows say what each tab shows, and what is typed there searches their screens
    bool  tabs_preview = true;      ///< the tabs page shows the selected tab's screen beside the list
    bool  decorations = false;      ///< the system title bar; off: the tab strip is the title area (restart to apply)
    bool  option_as_alt = false;    ///< macOS: ⌥ is Alt/Meta for the shell, not a character key (restart to apply)
    /// The strip shows with one tab too. Off on an undecorated window, the
    /// window's buttons float small in the top-left corner instead.
    [[nodiscard]] bool strip_always() const noexcept { return tabs_always; }
    TabStyle tab_style = TabStyle::line;
    TabTitle tab_title = TabTitle::folder_program;
    TabClose tab_close = TabClose::hover;
    TabAnim  tab_anim = TabAnim::slide;    ///< how the active marker moves between tabs
    float tab_height = 22.0f;
    static constexpr float kTabHeightMin = 14.0f;   ///< the shortest strip (its words shrink to fit), every style
    static constexpr float kTabHeightMax = 60.0f;
    float tab_width = 220.0f;       ///< the widest a tab grows
    float tab_radius = -1.0f;       ///< tab corners, px; -1 = follow window.roundness
    bool  tab_bottom = false;       ///< the strip under the terminal instead of above
    bool  tab_icon = false;         ///< the process icon with its status ring
    bool  tab_subtitle = false;     ///< the second line: directory / elapsed
    bool  tab_activity = false;     ///< the output sparkline
    bool  tab_colors = true;        ///< each tab tinted by its directory
    bool  tab_new_button = true;
    bool  copy_on_select = true;
    /// selection.follow_output: while text is selected, new output scrolls the
    /// view on as usual (off: the view holds still on the selection, so what
    /// you are selecting from a running build does not scroll out from under you)
    bool  sel_follow = false;
    float pane_dim = 0.3f;          ///< panes.dim: how far an inactive pane fades back (0 = not at all)
    bool  pane_grips = true;        ///< panes.grips: a handle atop each pane of a split, to drag it elsewhere
    bool  tips = true;              ///< panes.tips: a tip, once a run, the first time you split or open a second tab
    bool  sel_toolbar = true;       ///< a chip by the selection: size, copy, find, open
    bool  sel_flash = true;         ///< the selection flashes when it is copied
    PasteConfirm paste_confirm = PasteConfirm::multiline;
    /// A program reading the clipboard (OSC 52 / OSC 5522, local or over ssh):
    /// ask: right after a paste key in its tab (ctrl+v, alt+v), with a paste
    /// event's password, or when allowed for the tab, it reads at once;
    /// otherwise the window asks. allow: always. never: refused.
    ClipboardRead clipboard_read = ClipboardRead::ask;
    CloseConfirm close_confirm = CloseConfirm::running;
    bool  visual_bell = true;
    bool  bell_shake = true;        ///< the window shakes on BEL
    bool  links_need_ctrl = true;   ///< ctrl+click opens links (plain click selects)
    // ssh (ctrl+shift+h): the hosts page and ssh tabs
    bool  ssh_multiplex = true;     ///< share one connection per host (ControlMaster) unless ~/.ssh/config chooses
    bool  ssh_keepalive = true;     ///< ServerAliveInterval 15: notice a dead link in a minute, not hours
    bool  ssh_known_hosts = true;   ///< list machines from ~/.ssh/known_hosts too
    bool  ssh_prod_guard = true;    ///< a prod host (by name or hosts.vibe) is marked in red on its tab and frame
    bool  ssh_reconnect = true;     ///< a dropped ssh tab reconnects by itself instead of closing
    bool  ssh_follow = true;        ///< a new tab / pane from an ssh tab is another shell on that host, in its folder
    bool  ssh_keep_there = true;    ///< with tabs.keep: an ssh tab runs in the host's own keeper (hand there) and outlives everything here

    // not settings: launch options
    std::string shell;          ///< [main] shell (from the file)
    std::string shell_cli;      ///< -e CMD: this run only, never saved
    std::string tabs_of;        ///< --tabs-of MACHINE: this window opens with every tab of that machine (this run only)
    std::vector<std::string> tabs_pick;   ///< --tab ADDRESS#ID (each): this window opens with these tabs of the keepers at ADDRESS ("": this user's)
    std::vector<std::string> shell_args;   ///< argv for shell_cli, already split (hand's own fixtures): no runner, no quoting
    /// [main] url_launcher=: a program run with the link, or empty for the
    /// system's own opener (open on macOS, xdg-open, the Windows shell).
    std::string url_launcher;
    bool        demo = false;
};

// ── the table ──────────────────────────────────────────────────────────────
/// Every setting as the panel shows it; shortcut words in the hints ({cmd},
/// {newtab}) are written for `keymap` -- ⌘ on the Mac, ctrl on the PC.
[[nodiscard]] std::vector<mayag::dsl::SettingSpec> setting_specs(const Config& c, mayag::Keymap keymap = mayag::native_keymap());
/// A hash of every value the settings table shows (for memoising the panel).
[[nodiscard]] std::uint64_t settings_key(const Config& c);
/// Apply a panel edit. Returns true when the config changed.
bool setting_apply(Config& c, const mayag::dsl::SettingEdit& e);
/// The fixed look the scripted runs (the self-test, --png shots) draw and
/// measure in, whatever the defaults become: a solid window, Atom One Dark,
/// the macOS glyph weight, the strip with one tab too. Launch options and
/// fonts are left alone.
[[nodiscard]] Config reference_config(Config c = {});

// ── derived values ─────────────────────────────────────────────────────────
[[nodiscard]] Palette palette_of(const Config& c);

// ── colour schemes: the catalogue, then the user's themes ──────────────────
[[nodiscard]] std::size_t preset_count();
[[nodiscard]] std::string_view preset_name(std::size_t i);
[[nodiscard]] Palette preset_palette(std::size_t i);
/// The index of a catalogue scheme by name (exact, then case-insensitive), or -1.
[[nodiscard]] int preset_find(std::string_view name);
/// The scheme in use: its index in catalogue-then-themes order (colors.scheme,
/// or colors.pair while the desktop is on the pair's side).
[[nodiscard]] std::size_t scheme_in_use(const Config& c);
/// The pair is the one in use now (the desktop turned to its side).
[[nodiscard]] bool pair_in_use(const Config& c);
/// Pick scheme `i` (catalogue-then-themes) for the side in use: the pair
/// while it is, else colors.scheme.
void set_scheme_in_use(Config& c, std::size_t i);
/// Delete the user's theme `t` (an index into themes): whatever picked it
/// (the scheme, the pair) goes to its base scheme.
void remove_theme(Config& c, std::size_t t);
/// A light scheme by index (catalogue-then-themes).
[[nodiscard]] bool scheme_is_light(const Config& c, std::size_t i);
/// The user's theme in use, or nullptr when it is a catalogue scheme.
[[nodiscard]] const UserTheme* theme_in_use(const Config& c);
[[nodiscard]] UserTheme* theme_in_use(Config& c);
/// The scheme in use as a theme of the user's own: a catalogue scheme is
/// copied first ("Dracula (edited)") and the copy picked. For editing.
UserTheme& theme_to_edit(Config& c);
/// A light scheme: its paper brighter than its text.
[[nodiscard]] bool light_paper(std::uint32_t bg, std::uint32_t fg);
/// A name no theme or catalogue scheme has yet: `want`, else "want 2", ...
[[nodiscard]] std::string theme_name_free(const Config& c, std::string want);
/// Monospace faces found at startup (main sets them; family index → name).

/// Match font_family_wanted (from hand.vibe) against `fonts` (found on this
/// machine), setting font_family. Returns a problem, or "".
std::string resolve_font_family(Config& c);
/// One installed family: its name, and whether every cut is fixed-pitch.
struct InstalledFamily { std::string name; bool monospace = false; };
/// Every family installed, as the two menus list them (main fills them at
/// start from mayag's font database). `system_ui`: the platform's own UI
/// faces, best first (mayag's ui_font_families) -- the interface's default.
void fill_font_lists(Config& c, const std::vector<InstalledFamily>& installed, std::span<const std::string_view> system_ui = {});
/// The role the chrome's text is set in (font.ui): FontFamily::ui when no
/// UI family was found.
[[nodiscard]] mayag::FontFamily ui_family_of(const Config& c);
/// The family font.family / font.ui name now ("" when none was found).
[[nodiscard]] std::string term_font_name(const Config& c);
[[nodiscard]] std::string ui_font_name(const Config& c);

// ── the file ───────────────────────────────────────────────────────────────
[[nodiscard]] std::string config_path();   ///< $HAND_CONFIG or ~/.config/hand/hand.vibe
/// Read the file over `c`. Unknown keys/bad values are skipped; returns a
/// short message for each, empty when clean.
std::string config_load(Config& c, const std::string& path);
bool config_save(const Config& c, const std::string& path);

}  // namespace hand

#pragma once
// hand::Config — everything configurable, and the one table describing it.
//
// Every setting is a row in src/config/settings.cpp: section, key, hint, kind,
// range, and a get/set pair over Config. That single table generates the
// settings panel (mayag settings_panel), reads and writes ~/.config/hand/
// hand.vibe, and validates input. Adding a setting is adding a row.

#include <hand/core/palette.hpp>

#include <mayag/widget/settings_panel.hpp>
#include <mayag/widget/tab_strip.hpp>
#include <mayag/widget/terminal/cursor_fx.hpp>

#include <cstdint>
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
enum class TabTitle : std::uint8_t { smart, folder, program, shell };   ///< what a tab is named after
/// When a paste asks first.
enum class PasteConfirm : std::uint8_t { never, risky, multiline, unbracketed };
/// When closing a tab / the window asks first.
enum class CloseConfirm : std::uint8_t { never, running, always };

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
    /// The face the chrome is set in (tabs, settings, dialogs, the file pane):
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
    /// font.look: how glyphs are drawn. 0 macOS weight (the default, drawn the
    /// same on every platform); 1 the thinner FreeType look: exact outlines
    /// and light vertical hinting.
    int   font_look = 0;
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
    int   scheme = -1;              ///< index into the catalogue; -1 = default (One Dark)
    bool  bold_is_bright = true;
    float min_contrast = 1.0f;      ///< every glyph at least this contrast on its background (1 = the scheme as is)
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
    float      cursor_trail = 1.0f;               ///< trail length: scales kitty's decay (0.1 s lead, 0.4 s tail); 0 = none
    bool  cursor_glow = false;
    bool  motion = true;            ///< fades and slides: cursor blink, panels, new lines       ///< a soft light under the cursor
    // window
    float padding = 8.0f;
    float opacity = 1.0f;
    float roundness = 1.0f;         ///< every corner radius (panels, menus, tabs, controls); 0 = square
    // scrollback
    float scrollback = 10000.0f;
    float scroll_lines = 3.0f;
    bool  minimap = true;
    bool  smooth_scroll = true;     ///< glide through history, pixel by pixel
    float live_tail = 4.0f;         ///< rows of live output kept at the bottom while scrolled back (0 = off)
    bool  peek = true;              ///< hovering the minimap previews the command and lines there           ///< scrollbar map: prompts, failures, search hits
    // shell
    bool  shell_integration = true; ///< inject OSC 133/7 into fish/zsh/bash
    bool  shell_marks = true;       ///< prompt marks in the gutter
    float notify_after = 10.0f;     ///< seconds; notify when a longer command ends unfocused (0 = off)
    // behaviour
    bool  tabs_always = true;       ///< show the tab strip with one tab too (else: from the second)
    bool  decorations = false;      ///< the system title bar; off: the tab strip is the title area (restart to apply)
    bool  option_as_alt = false;    ///< macOS: ⌥ is Alt/Meta for the shell, not a character key (restart to apply)
    /// The strip shows with one tab too. Off on an undecorated window, the
    /// window's buttons float small in the top-right corner instead.
    [[nodiscard]] bool strip_always() const noexcept { return tabs_always; }
    TabStyle tab_style = TabStyle::line;
    TabTitle tab_title = TabTitle::smart;
    TabClose tab_close = TabClose::hover;
    TabAnim  tab_anim = TabAnim::slide;    ///< how the active marker moves between tabs
    float tab_height = 26.0f;
    float tab_width = 220.0f;       ///< the widest a tab grows
    float tab_radius = -1.0f;       ///< tab corners, px; -1 = follow window.roundness
    bool  tab_bottom = false;       ///< the strip under the terminal instead of above
    bool  tab_icon = false;         ///< the process icon with its status ring
    bool  tab_subtitle = false;     ///< the second line: directory / elapsed
    bool  tab_activity = false;     ///< the output sparkline
    bool  tab_colors = false;       ///< each tab tinted by its directory
    bool  tab_new_button = true;
    bool  copy_on_select = false;
    bool  sel_toolbar = true;       ///< a chip by the selection: size, copy, find, open
    bool  sel_flash = true;         ///< the selection flashes when it is copied
    PasteConfirm paste_confirm = PasteConfirm::multiline;
    CloseConfirm close_confirm = CloseConfirm::running;
    bool  visual_bell = true;
    bool  bell_shake = false;       ///< the window shakes on BEL
    bool  links_need_ctrl = true;   ///< ctrl+click opens links (plain click selects)
    // ssh (ctrl+shift+s): the host picker and connections
    bool  ssh_multiplex = true;     ///< share one connection per host (ControlMaster) unless ~/.ssh/config chooses
    bool  ssh_keepalive = true;     ///< ServerAliveInterval 15: notice a dead link in a minute, not hours
    bool  ssh_known_hosts = true;   ///< list machines from ~/.ssh/known_hosts too
    bool  ssh_prod_guard = true;    ///< a prod host (by name or hosts.vibe) is marked in red on its tab and frame
    bool  ssh_reconnect = true;     ///< a dropped ssh tab offers to reconnect instead of closing
    // files: the pane beside the terminal (ctrl+shift+e)
    bool  files_left = true;        ///< dock on the left (off: the right)
    float files_width = 300.0f;     ///< px; dragging its edge sets this
    bool  files_open = false;       ///< open when hand starts
    bool  files_tree = true;        ///< a tree of the workspace (Zed); off: one folder at a time, moving with the shell's cd
    bool  files_compact = true;     ///< density: compact (Zed's: tight rows, slim toolbar, no hint footer); off: comfortable
    float files_font_size = 0.0f;   ///< names, px; 0 = auto (compact: the interface's size, like Zed; comfortable: the terminal's)
    bool  files_hidden = false;     ///< show dotfiles
    bool  files_dirs_first = true;
    int   files_sort = 0;           ///< name / modified / size / type
    bool  files_git = true;         ///< colour files and folders by git status (local folders in a repo)
    bool  files_size_bars = true;   ///< a bar under each file: its size against the folder's largest
    bool  files_age = false;        ///< how long ago each file changed ("4m", "2d")
    bool  files_type_colors = true; ///< icons tinted by kind: code, config, docs, images, archives
    bool  files_watch = true;       ///< re-read the folder while open; new and changed files glow
    bool  files_preview = false;    ///< the selected file's first lines under the list
    float files_preview_lines = 12.0f;
    // the editor (editor tabs)
    bool  editor_wrap = false;          ///< soft-wrap long lines at the window's edge (alt+z toggles)
    bool  editor_trim = true;           ///< saving drops trailing spaces and tabs (the lines you edited)
    bool  editor_final_newline = true;  ///< saving ends the file with exactly one newline
    bool  editor_minimap = true;        ///< the file at a glance, beside the code
    bool  editor_gutter = true;         ///< git's added / changed / deleted marks beside the line numbers
    // how it looks
    float editor_font_size = 0.0f;      ///< px; 0 = the terminal's size
    float editor_line_height = 1.3f;    ///< multiple of the font size
    bool  editor_ligatures = false;     ///< the font's ligatures (=> != ...) in code
    int   editor_cursor = 0;            ///< 0 beam, 1 block, 2 underline
    int   editor_line_numbers = 0;      ///< 0 on, 1 relative to the caret, 2 off
    bool  editor_indent_guides = true;
    bool  editor_current_line = true;   ///< the caret's line, lit
    bool  editor_occurrences = true;    ///< the word at the caret, lit where else it appears
    bool  editor_whitespace = false;    ///< show spaces and tabs
    bool  editor_rainbow = true;        ///< brackets coloured by depth
    bool  editor_sticky = true;         ///< enclosing scopes pinned at the top while scrolling
    float editor_ruler = 0.0f;          ///< a guide at this column (0 = none)
    float editor_ruler2 = 0.0f;         ///< a second one (0 = none)
    // how it types
    int   editor_tab_size = 0;          ///< 0 = as the file does (detected), else 2 / 4 / 8
    int   editor_indent = 0;            ///< 0 = as the file does, 1 spaces, 2 tabs
    bool  editor_auto_pairs = true;     ///< ( [ { " ' close themselves
    bool  editor_auto_indent = true;    ///< Enter keeps the indent
    bool  editor_completion = true;     ///< suggestions as you type (off: ctrl+space asks)
    int   editor_autosave = 0;          ///< 0 off, 1 when you leave the file (tab or window), 2 a second after you stop typing

    // not settings: launch options
    std::string shell;          ///< [main] shell (from the file)
    std::string shell_cli;      ///< -e CMD: this run only, never saved
    std::vector<std::string> shell_args;   ///< argv for shell_cli, already split (hand's own fixtures): no runner, no quoting
    /// [main] url_launcher=: a program run with the link, or empty for the
    /// system's own opener (open on macOS, xdg-open, the Windows shell).
    std::string url_launcher;
    bool        demo = false;
};

// ── the table ──────────────────────────────────────────────────────────────
[[nodiscard]] std::size_t setting_count();
/// Every setting as the panel shows it; shortcut words in the hints ({cmd},
/// {newtab}) are written for `keymap` -- ⌘ on the Mac, ctrl on the PC.
[[nodiscard]] std::vector<mayag::dsl::SettingSpec> setting_specs(const Config& c, mayag::Keymap keymap = mayag::native_keymap());
/// A hash of every value the settings table shows (for memoising the panel).
[[nodiscard]] std::uint64_t settings_key(const Config& c);
/// Apply a panel edit. Returns true when the config changed.
bool setting_apply(Config& c, const mayag::dsl::SettingEdit& e);

// ── derived values ─────────────────────────────────────────────────────────
[[nodiscard]] Palette palette_of(const Config& c);
[[nodiscard]] std::size_t scheme_count();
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

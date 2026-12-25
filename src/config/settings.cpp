// hand settings — the table, hand.vibe, the scheme catalogue.
// The only TU that compiles the scheme catalogue (tools/gen_schemes.py).

#include <hand/config/config.hpp>
#include <hand/config/schemes_gen.hpp>
#include <hand/config/theme.hpp>
#include <mayag/font/features.hpp>
#include <vibe.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <sstream>
#include <utility>

namespace hand {

namespace dsl = mayag::dsl;
using Kind = dsl::SettingSpec::Kind;

namespace {


std::size_t default_scheme() {
    static const std::size_t i = [] {
        for (std::size_t k = 0; k < presets::all.size(); ++k)
            if (presets::all[k].name == "Aztec Sunset") return k;
        return std::size_t{0};
    }();
    return i;
}
/// colors.scheme itself, whatever the desktop says.
std::size_t primary_index(const Config& c) {
    const std::size_t n = presets::all.size() + c.themes.size();
    return c.scheme < 0 || static_cast<std::size_t>(c.scheme) >= n ? default_scheme() : static_cast<std::size_t>(c.scheme);
}
std::optional<std::size_t> pair_index(const Config& c) {
    const std::size_t n = presets::all.size() + c.themes.size();
    if (c.scheme_pair < 0 || static_cast<std::size_t>(c.scheme_pair) >= n) return std::nullopt;
    return static_cast<std::size_t>(c.scheme_pair);
}
/// The pair is drawn when the desktop is on its side and the scheme is not.
bool pair_active(const Config& c) {
    const auto p = pair_index(c);
    if (!p || c.desktop == Appearance::unknown) return false;
    const bool want_light = c.desktop == Appearance::light;
    return scheme_is_light(c, primary_index(c)) != want_light && scheme_is_light(c, *p) == want_light;
}
std::size_t scheme_index(const Config& c) { return pair_active(c) ? *pair_index(c) : primary_index(c); }

/// colors.pair as its row shows it: "none", then every scheme. While the
/// pair is in use the row shows (and sets) the other one, colors.scheme:
/// the scheme row is always the one on screen.
float pair_row_get(const Config& c) {
    if (pair_active(c)) return static_cast<float>(primary_index(c) + 1);
    const auto p = pair_index(c);
    return p ? static_cast<float>(*p + 1) : 0.0f;
}
void pair_row_set(Config& c, float v) {
    const int i = static_cast<int>(v) - 1;
    if (!pair_active(c)) { c.scheme_pair = i; return; }
    if (i < 0) { c.scheme = c.scheme_pair; c.scheme_pair = -1; return; }   // none: the one on screen stays
    c.scheme = i;
}
std::string pair_hint(const Config& c) {
    const auto p = pair_index(c);
    if (!p) return "a second scheme for the desktop's other side (a light one to a dark scheme); hand switches as the desktop turns";
    const std::size_t a = primary_index(c);
    const auto name = [&](std::size_t i) {
        return std::string{i < presets::all.size() ? presets::all[i].name : std::string_view{c.themes[i - presets::all.size()].name}};
    };
    const bool la = scheme_is_light(c, a), lp = scheme_is_light(c, *p);
    if (la == lp) return name(a) + " and " + name(*p) + " are both " + (la ? "light" : "dark") + ": pair a " + (la ? "dark" : "light") + " one";
    const char* side = la ? "dark" : "light";   // the side the pair is for
    if (c.desktop == Appearance::unknown)
        return name(a) + " (" + (la ? "light" : "dark") + ") and " + name(*p) + " (" + side + ") as the desktop turns; it has not said which it is";
    const std::size_t now = scheme_index(c), other = now == a ? *p : a;
    const bool light_now = c.desktop == Appearance::light;
    return std::string{"the desktop is "} + (light_now ? "light" : "dark") + ": " + name(now) + " now, " + name(other) + " when it turns " +
           (light_now ? "dark" : "light");
}

/// Every scheme the menu offers: the catalogue, then the user's own themes.
std::vector<std::string> scheme_names(const Config& c = {}) {
    std::vector<std::string> v;
    v.reserve(presets::all.size() + c.themes.size());
    for (const auto& p : presets::all) v.emplace_back(p.name);
    for (const auto& t : c.themes) v.push_back(t.name);
    return v;
}
std::vector<std::string> pair_names(const Config& c) {
    std::vector<std::string> v = scheme_names(c);
    v.insert(v.begin(), "none");
    return v;
}

std::string scheme_hint(const Config& c) {
    std::string h = std::to_string(presets::all.size()) + " schemes from iTerm2-Color-Schemes";
    if (!c.themes.empty()) h += ", " + std::to_string(c.themes.size()) + " of your own";
    return h + "; make your own on the Theme page";
}

struct Row {
    const char* section;
    const char* key;
    const char* hint;
    Kind        kind;
    float       lo, hi, step;
    int         decimals;
    const char* unit;
    float       scale;
    std::vector<std::string> (*options)(const Config&);
    float (*get)(const Config&);
    void (*set)(Config&, float);
};

#define GET(expr) [](const Config& c) -> float { return static_cast<float>(expr); }
#define SET(stmt) [](Config& c, float v) { (void)v; stmt; }
using Opts = std::vector<std::string> (*)(const Config&);
constexpr Opts none = nullptr;

const std::vector<Row>& rows() {
    static const std::vector<Row> r = {
        {"font", "family", "the monospace face (found on this machine)", Kind::cycle, 0, 0, 0, 0, "", 1,
         [](const Config& c) { return c.fonts.empty() ? std::vector<std::string>{"default"} : c.fonts; },
         GET(c.font_family), SET(c.font_family = static_cast<int>(v))},
        {"font", "size", "the terminal's text, px ({cmd} +/- / 0)", Kind::number, 6, 32, 0.5f, 1, "px", 1, none,
         GET(c.font_size), SET(c.font_size = v)},
        {"font", "line_height", "row height as a multiple of the size", Kind::number, 1.0f, 2.0f, 0.05f, 2, "\u00D7", 1, none,
         GET(c.line_height), SET(c.line_height = v)},
        {"font", "cell_width", "column width as a multiple of the face's, glyphs centred", Kind::number, 0.75f, 1.5f, 0.01f, 2, "\u00D7", 1, none,
         GET(c.cell_width), SET(c.cell_width = v)},
        {"font", "ligatures", "programming ligatures (-> != ===), each on its own cells", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.font_ligatures), SET(c.font_ligatures = v > 0.5f)},
        {"font", "ui", "the face of tabs, panels and dialogs (found on this machine)", Kind::cycle, 0, 0, 0, 0, "", 1,
         [](const Config& c) { return c.ui_fonts.empty() ? std::vector<std::string>{"default"} : c.ui_fonts; },
         GET(c.ui_font), SET(c.ui_font = static_cast<int>(v))},
        {"font", "ui_size", "tabs, panels, menus and dialogs, px ({cmd}+shift +/- / 0)", Kind::number, 9, 20, 0.5f, 1, "px", 1, none,
         GET(c.ui_font_size), SET(c.ui_font_size = v)},
        {"font", "ui_follows", "{cmd} +/- zooms the interface too, like a browser", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.ui_follows), SET(c.ui_follows = v > 0.5f)},
        {"font", "look", "how glyphs are drawn: macos (heavier stems, as on a Mac) or freetype (exact outlines, light hinting, light text blended in linear light as kitty and ghostty draw it)", Kind::choice, 0, 1, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"macos", "freetype"}; },
         GET(c.font_look), SET(c.font_look = std::clamp(static_cast<int>(v), 0, 1))},
        {"font", "antialias", "greyscale, or subpixel (lcd-rgb / lcd-bgr: the colour stripe of your display; sharper, off over a translucent window)", Kind::choice, 0, 2, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"greyscale", "lcd-rgb", "lcd-bgr"}; },
         GET(c.font_antialias), SET(c.font_antialias = std::clamp(static_cast<int>(v), 0, 2))},

        {"colors", "scheme", "", Kind::cycle, 0, 0, 0, 0, "", 1, scheme_names,
         GET(scheme_index(c)), SET(set_scheme_in_use(c, static_cast<std::size_t>(v)))},
        {"colors", "pair", "", Kind::cycle, 0, 0, 0, 0, "", 1, pair_names,
         GET(pair_row_get(c)), SET(pair_row_set(c, v))},
        {"colors", "bold_is_bright", "bold text in the bright ANSI colours (red as bright red), as xterm does; colours a program names exactly stay as named", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.bold_is_bright), SET(c.bold_is_bright = v > 0.5f)},
        {"colors", "min_contrast", "lift text to at least this contrast on its background, keeping its hue (1 = off, 4.5 = WCAG body text)",
         Kind::number, 1, 7, 0.1f, 1, ":1", 1, none,
         GET(c.min_contrast), SET(c.min_contrast = v)},
        {"colors", "distinguish", "text a program draws in a palette colour on a palette ground it vanishes into (a grey label on a grey chip) is lifted to readable; colours named exactly are left alone",
         Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.distinguish), SET(c.distinguish = v > 0.5f)},
        {"colors", "faint", "how much of faint (dim) text shows over its background, mixed evenly for every hue",
         Kind::number, 0.2f, 1, 0.05f, 0, "%", 100, none,
         GET(c.faint), SET(c.faint = v)},
        {"colors", "dim_unfocused", "darken the terminal when the window loses focus", Kind::number, 0, 0.6f, 0.05f, 0, "%", 100, none,
         GET(c.dim_unfocused), SET(c.dim_unfocused = v)},

        {"window", "padding", "space around the grid", Kind::number, 0, 40, 1, 0, "px", 1, none,
         GET(c.padding), SET(c.padding = v)},
        {"window", "extend", "a full-screen program's bars and panels run on through the padding to the window's edges", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.extend), SET(c.extend = v > 0.5f)},
        {"window", "roundness", "every corner: panels, menus, tabs, controls, the window's own (0 = square)", Kind::number, 0, 2.5f, 0.05f, 2, "\u00D7", 1, none,
         GET(c.roundness), SET(c.roundness = v)},
        {"window", "look", "one choice for the glass below: solid; glass (translucent, blurred, a glossy light); frosted (heavily blurred, nearly solid); clear (see-through) -- then tune any of them", Kind::choice, 0, 4, 1, 0, "", 1,
         [](const Config&) { const auto n = Config::look_names(); return std::vector<std::string>(n.begin(), n.end()); },
         GET(c.look()), SET(c.set_look(static_cast<int>(v)))},
        {"window", "opacity", "background opacity: the desktop shows through the paper (text stays solid)", Kind::number, 0.5f, 1.0f, 0.02f, 0, "%", 100, none,
         GET(c.opacity), SET(c.opacity = v)},
        {"window", "blur", "blur what shows through a translucent window: frosted glass (macOS)", Kind::number, 0, 80, 2, 0, "px", 1, none,
         GET(c.blur), SET(c.blur = v)},
        {"window", "sheen", "a glossy light: a soft glow down from the top, and a bright rim round the edge", Kind::number, 0, 1, 0.05f, 0, "%", 100, none,
         GET(c.sheen), SET(c.sheen = v)},

        {"cursor", "style", "the default shape (apps may change it)", Kind::choice, 0, 2, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"block", "beam", "underline"}; },
         GET(static_cast<int>(c.cursor)), SET(c.cursor = static_cast<CursorShape>(std::clamp(static_cast<int>(v), 0, 2)))},
        {"cursor", "blink", "blink while the window is focused", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.cursor_blink), SET(c.cursor_blink = v > 0.5f)},
        {"cursor", "blink_rate", "half a blink period", Kind::number, 200, 1500, 50, 0, "ms", 1, none,
         GET(c.blink_ms), SET(c.blink_ms = v)},
        {"cursor", "glow", "a soft light around the cursor", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.cursor_glow), SET(c.cursor_glow = v > 0.5f)},

        {"motion", "cursor", "how the cursor travels: smear (there at once, the trail stretches after it, as kitty), glide, spring (overshoots)", Kind::choice, 0, 3, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"none", "glide", "spring", "smear"}; },
         GET(static_cast<int>(c.cursor_anim)), SET(c.cursor_anim = static_cast<CursorAnim>(std::clamp(static_cast<int>(v), 0, 3)))},
        {"motion", "effect", "a little show at the cursor as you type (fireworks: on Enter)", Kind::cycle, 0, 0, 0, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"none", "ripple", "sonicboom", "wireframe", "pixiedust", "railgun", "torpedo", "fireworks"}; },
         GET(static_cast<int>(c.cursor_fx)), SET(c.cursor_fx = static_cast<CursorFx>(std::clamp(static_cast<int>(v), 0, 7)))},
        {"motion", "trail", "how long the cursor's comet lingers on a jump -- 0 none, 1 quick, 2 a comet, 4 a long streak", Kind::number, 0.0f, 4.0f, 0.1f, 1, "\u00D7", 1, none,
         GET(c.cursor_trail), SET(c.cursor_trail = v)},
        {"motion", "blink", "how the cursor blinks", Kind::choice, 0, 2, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"hard", "fade", "breathe"}; },
         GET(static_cast<int>(c.blink_style)), SET(c.blink_style = static_cast<BlinkStyle>(std::clamp(static_cast<int>(v), 0, 2)))},
        {"motion", "speed", "how fast every animation runs", Kind::number, 0.25f, 3.0f, 0.05f, 2, "\u00D7", 1, none,
         GET(c.motion_speed), SET(c.motion_speed = v)},
        {"motion", "interface", "panels fade in and out, new lines glide up", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.motion), SET(c.motion = v > 0.5f)},

        {"scrollback", "lines", "history kept above the screen (changing it clears history)", Kind::number, 0, 100000, 1000, 0, "", 1, none,
         GET(c.scrollback), SET(c.scrollback = v)},
        {"scrollback", "wheel_lines", "lines per wheel notch", Kind::number, 1, 15, 1, 0, "", 1, none,
         GET(c.scroll_lines), SET(c.scroll_lines = v)},
        {"scrollback", "smooth", "glide through history instead of jumping a row at a time", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.smooth_scroll), SET(c.smooth_scroll = v > 0.5f)},
        {"scrollback", "live_tail", "rows of live output pinned at the bottom while you read history (0 = off)", Kind::number, 0, 10, 1, 0, "", 1, none,
         GET(c.live_tail), SET(c.live_tail = v)},
        {"scrollback", "peek", "hovering the minimap previews the command and lines there", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.peek), SET(c.peek = v > 0.5f)},
        {"scrollback", "minimap", "a scrollbar that maps the history: its text, every prompt, failures and search hits", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.minimap), SET(c.minimap = v > 0.5f)},
        {"scrollback", "minimap_open", "when the map opens: as the pointer nears it, always (the text makes room), or never (a slim scrollbar)", Kind::choice, 0, 2, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"hover", "always", "never"}; },
         GET(c.minimap_open), SET(c.minimap_open = std::clamp(static_cast<int>(v), 0, 2))},
        {"scrollback", "minimap_width", "how wide the map opens", Kind::number, 48, 240, 4, 0, "px", 1, none,
         GET(c.minimap_width), SET(c.minimap_width = v)},
        {"scrollback", "minimap_rest", "how wide the strip is at rest (the text gives up this much)", Kind::number, 4, 24, 1, 0, "px", 1, none,
         GET(c.minimap_rest), SET(c.minimap_rest = v)},
        {"scrollback", "minimap_text", "draw the history's own text, in its colours (off: only the marks)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.minimap_text), SET(c.minimap_text = v > 0.5f)},
        {"scrollback", "minimap_status", "a stripe down the edge per command: green ok, red failed, blue running", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.minimap_status), SET(c.minimap_status = v > 0.5f)},
        {"scrollback", "minimap_prompts", "a line across the open map at each prompt", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.minimap_prompts), SET(c.minimap_prompts = v > 0.5f)},
        {"scrollback", "minimap_matches", "search hits, marked on the map's right edge", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.minimap_matches), SET(c.minimap_matches = v > 0.5f)},
        {"scrollback", "minimap_shade", "dim the history outside what's on screen, when the map is open", Kind::number, 0, 0.8f, 0.05f, 0, "%", 100, none,
         GET(c.minimap_shade), SET(c.minimap_shade = v)},
        {"scrollback", "minimap_opacity", "the open map's background over the terminal", Kind::number, 0.3f, 1.0f, 0.05f, 0, "%", 100, none,
         GET(c.minimap_opacity), SET(c.minimap_opacity = v)},

        {"shell", "integration", "mark prompts and exit codes in fish, zsh, bash (new windows)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.shell_integration), SET(c.shell_integration = v > 0.5f)},
        {"shell", "marks", "show each command's result in the gutter", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.shell_marks), SET(c.shell_marks = v > 0.5f)},
        {"shell", "notify_after", "notify when a command this long ends while away (0 = off)", Kind::number, 0, 120, 1, 0, "s", 1, none,
         GET(c.notify_after), SET(c.notify_after = v)},

        {"window", "decorations", "the system title bar and border (off: the tab strip is the title area, with \u2212 \u25A1 \u00D7 on its right; restart to apply)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.decorations), SET(c.decorations = v > 0.5f)},
        {"keyboard", "option_as_alt", "macOS: \u2325 is Alt/Meta for the shell (\u2325b, \u2325f in readline) instead of typing \u00E9 \u2122 \u2026 (restart to apply)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.option_as_alt), SET(c.option_as_alt = v > 0.5f)},
        {"tabs", "always", "show the tab strip even with a single tab ({newtab} opens a tab)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tabs_always), SET(c.tabs_always = v > 0.5f)},
        {"tabs", "new_tab", "where a new tab opens ({newtab}, the + button): next to the current tab, or at the end of the strip", Kind::choice, 0, 1, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"next", "end"}; },
         GET(c.tabs_new_end ? 1 : 0), SET(c.tabs_new_end = v > 0.5f)},
        {"tabs", "keep", "tabs outlive the window: closing hand, a crash or an update keeps every shell running, and the next hand opens them where they were", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tabs_keep), SET(c.tabs_keep = v > 0.5f)},
        {"tabs", "mirror", "a tab that another window or another computer shows stays live here too: its screen as it changes there, and enter takes it back (off: a still of it as it left)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tabs_mirror), SET(c.tabs_mirror = v > 0.5f)},
        {"tabs", "type_takes", "typing in a tab that another window or computer shows takes it back, and what you typed goes to it: the tab follows the keyboard you are at (off: enter takes it back, and nothing typed reaches a tab someone else has)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tabs_type_takes), SET(c.tabs_type_takes = v > 0.5f)},
        {"tabs", "glance", "the tabs page says what each tab shows now (its last line), and what you type there finds a tab by the words on its screen", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tabs_glance), SET(c.tabs_glance = v > 0.5f)},
        {"tabs", "preview", "the tabs page shows the selected tab's screen, live, before you open it", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tabs_preview), SET(c.tabs_preview = v > 0.5f)},
        {"tabs", "style", "how tabs look: line (tmux-like mono cells), powerline, tmux (its green bar), pill (a lifted card), underline, flat, browser (a tab that opens into the terminal), slant (angled tabs that overlap like cards in a stack), segment (a thumb in a track), capsule (a chip in each tab's colour), minimal (words), neon (a glowing bar)", Kind::cycle, 0, 11, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"pill", "underline", "flat", "line", "browser", "segment", "minimal", "powerline", "slant", "capsule", "neon", "tmux"}; },
         GET(static_cast<int>(c.tab_style)), SET(c.tab_style = static_cast<TabStyle>(std::clamp(static_cast<int>(v), 0, 11)))},
        {"tabs", "animation", "how the active marker moves: stretch (elastic), slide, instant", Kind::choice, 0, 2, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"stretch", "slide", "instant"}; },
         GET(static_cast<int>(c.tab_anim)), SET(c.tab_anim = static_cast<TabAnim>(std::clamp(static_cast<int>(v), 0, 2)))},
        {"tabs", "position", "the strip above or below the terminal", Kind::choice, 0, 1, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"top", "bottom"}; },
         GET(c.tab_bottom ? 1 : 0), SET(c.tab_bottom = v > 0.5f)},
        {"tabs", "title", "what a tab is named after (smart: the running command, else the program, else the folder; folder_program: the folder, then what runs in it, which a narrow tab drops first)", Kind::cycle, 0, 4, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"smart", "folder", "program", "shell", "folder_program"}; },
         GET(static_cast<int>(c.tab_title)), SET(c.tab_title = static_cast<TabTitle>(std::clamp(static_cast<int>(v), 0, 4)))},
        {"tabs", "height", "the strip's height, 14 to 60 (line: ~22, pill: ~36); below the words' size they shrink to fit", Kind::number, 14, 60, 1, 0, "px", 1, none,
         GET(c.tab_height), SET(c.tab_height = v)},
        {"tabs", "width", "the widest a tab grows", Kind::number, 110, 400, 2, 0, "px", 1, none,
         GET(c.tab_width), SET(c.tab_width = v)},
        {"tabs", "corners", "tab corner radius (-1: follow window.roundness)", Kind::number, -1, 20, 1, 0, "px", 1, none,
         GET(c.tab_radius), SET(c.tab_radius = v)},
        {"tabs", "close_button", "when a tab shows its close button", Kind::choice, 0, 2, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"hover", "always", "never"}; },
         GET(static_cast<int>(c.tab_close)), SET(c.tab_close = static_cast<TabClose>(std::clamp(static_cast<int>(v), 0, 2)))},
        {"tabs", "icon", "the program icon, with a ring that spins while a command runs", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tab_icon), SET(c.tab_icon = v > 0.5f)},
        {"tabs", "subtitle", "a second line: the directory, and the time while running", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tab_subtitle), SET(c.tab_subtitle = v > 0.5f)},
        {"tabs", "activity", "a sparkline of recent output", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tab_activity), SET(c.tab_activity = v > 0.5f)},
        {"tabs", "colors", "tint each tab by its directory (off: the accent)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tab_colors), SET(c.tab_colors = v > 0.5f)},
        {"tabs", "new_button", "the + button at the end of the strip", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tab_new_button), SET(c.tab_new_button = v > 0.5f)},
        {"panes", "dim", "how far an inactive pane fades back ({split} splits right, {splitdown} down, {panefocus} moves between them)", Kind::number, 0, 0.8f, 0.05f, 2, "", 1, none,
         GET(c.pane_dim), SET(c.pane_dim = v)},
        {"panes", "grips", "a handle at the top of each pane of a split: drag it to move the pane beside another, or onto the tab strip", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.pane_grips), SET(c.pane_grips = v > 0.5f)},
        {"panes", "tips", "a tip the first time you split or open a second tab ({arrange} or a right-click: everything panes can do)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.tips), SET(c.tips = v > 0.5f)},

        {"selection", "toolbar", "a chip by the selection: its size, and copy / find / open", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.sel_toolbar), SET(c.sel_toolbar = v > 0.5f)},
        {"selection", "flash", "the selection flashes when it is copied", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.sel_flash), SET(c.sel_flash = v > 0.5f)},
        {"selection", "follow_output", "while text is selected, new output scrolls the view on (off: the view holds still on what you selected)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.sel_follow), SET(c.sel_follow = v > 0.5f)},

        {"confirm", "paste", "ask before pasting: never, risky (sudo, rm -rf, curl|sh, control chars), any multi-line, or only into programs without bracketed paste", Kind::choice, 0, 3, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"never", "risky", "multiline", "unbracketed"}; },
         GET(static_cast<int>(c.paste_confirm)), SET(c.paste_confirm = static_cast<PasteConfirm>(std::clamp(static_cast<int>(v), 0, 3)))},
        {"confirm", "clipboard_read", "a program reading your clipboard (xibe or vim over ssh, OSC 52 / 5522): ask (it reads at once right after a paste key in its tab), allow, never", Kind::choice, 0, 2, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"ask", "allow", "never"}; },
         GET(static_cast<int>(c.clipboard_read)), SET(c.clipboard_read = static_cast<ClipboardRead>(std::clamp(static_cast<int>(v), 0, 2)))},
        {"confirm", "close", "ask before closing a tab or the window: never, while something runs, always", Kind::choice, 0, 2, 1, 0, "", 1,
         [](const Config&) { return std::vector<std::string>{"never", "running", "always"}; },
         GET(static_cast<int>(c.close_confirm)), SET(c.close_confirm = static_cast<CloseConfirm>(std::clamp(static_cast<int>(v), 0, 2)))},

        {"mouse", "copy_on_select", "selecting text copies it", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.copy_on_select), SET(c.copy_on_select = v > 0.5f)},
        {"mouse", "links_need_ctrl", "links open on {cmd}+click (off: any click)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.links_need_ctrl), SET(c.links_need_ctrl = v > 0.5f)},

        {"bell", "visual", "flash the screen on BEL", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.visual_bell), SET(c.visual_bell = v > 0.5f)},
        {"bell", "shake", "the window shakes on BEL", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.bell_shake), SET(c.bell_shake = v > 0.5f)},

        {"ssh", "multiplex", "one connection per host: a second tab or pane there opens instantly, one password prompt (off when ~/.ssh/config sets ControlMaster; not available with Windows' OpenSSH)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.ssh_multiplex), SET(c.ssh_multiplex = v > 0.5f)},
        {"ssh", "keepalive", "probe the link every 15 s, so a dead connection says so within a minute", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.ssh_keepalive), SET(c.ssh_keepalive = v > 0.5f)},
        {"ssh", "known_hosts", "also list machines from ~/.ssh/known_hosts on the hosts page (ctrl+shift+h)", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.ssh_known_hosts), SET(c.ssh_known_hosts = v > 0.5f)},
        {"ssh", "prod_guard", "mark production hosts in red on the tab and around the terminal", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.ssh_prod_guard), SET(c.ssh_prod_guard = v > 0.5f)},
        {"ssh", "reconnect", "when an ssh tab drops, keep it open and reconnect by itself", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.ssh_reconnect), SET(c.ssh_reconnect = v > 0.5f)},
        {"ssh", "follow", "a new tab or pane from an ssh tab opens on the same host, in its folder", Kind::toggle, 0, 1, 1, 0, "", 1, none,
         GET(c.ssh_follow), SET(c.ssh_follow = v > 0.5f)},
        {"ssh", "keep_there", "with tabs.keep, an ssh tab runs on the host itself (when hand is there): it survives closing hand, a reboot here and a dropped network",
         Kind::toggle, 0, 1, 1, 0, "", 1, none, GET(c.ssh_keep_there), SET(c.ssh_keep_there = v > 0.5f)},
    };
    return r;
}
#undef GET
#undef SET

const char* icon_of(std::string_view section, const Config& c) {
    const bool nerd = !c.fonts.empty() && c.fonts.front().find("Nerd") != std::string::npos;
    if (!nerd) {   // plain glyphs every mono face has
        if (section == "font") return "Aa";
        if (section == "colors") return "\u25D0";
        if (section == "cursor") return "\u2588";
        if (section == "window") return "\u25A2";
        if (section == "scrollback") return "\u2195";
        if (section == "mouse") return "\u2196";
        if (section == "bell") return "!";
        if (section == "shell") return "$";
        if (section == "motion") return "~";
        if (section == "tabs") return "#";
        if (section == "panes") return "\u25EB";
        if (section == "selection") return "[";
        if (section == "confirm") return "?";
        if (section == "ssh") return "\u21C4";
        return "\u2022";
    }
    if (section == "font") return "\uF031";
    if (section == "colors") return "\uF1FC";
    if (section == "cursor") return "\uF246";
    if (section == "window") return "\uF2D0";
    if (section == "scrollback") return "\uF1DA";
    if (section == "mouse") return "\uF245";
    if (section == "bell") return "\uF0F3";
    if (section == "shell") return "\uF489";
    if (section == "motion") return "\uF135";
    if (section == "tabs") return "\uF2D2";
    if (section == "panes") return "\uF0DB";
    if (section == "selection") return "\uF246";
    if (section == "confirm") return "\uF071";
    if (section == "ssh") return "\uF233";
    return "\u2022";
}

/// Every scheme as 8 preview chips: paper, ink, red, green, yellow, blue, magenta, cyan.
std::vector<std::array<std::uint32_t, 8>> scheme_swatches(const Config& c) {
    static const auto cat = [] {
        std::vector<std::array<std::uint32_t, 8>> out;
        out.reserve(presets::all.size());
        for (const auto& p : presets::all)
            out.push_back({p.paper, p.ink, p.ansi[1], p.ansi[2], p.ansi[3], p.ansi[4], p.ansi[5], p.ansi[6]});
        return out;
    }();
    auto v = cat;
    for (const auto& t : c.themes)
        v.push_back({t.pal.bg, t.pal.fg, t.pal.ansi[1], t.pal.ansi[2], t.pal.ansi[3], t.pal.ansi[4], t.pal.ansi[5], t.pal.ansi[6]});
    return v;
}

/// A hint's shortcut words for a keymap: {cmd} is ⌘ on the Mac and ctrl on
/// the PC; {newtab} the new-tab chord (⌘T / ctrl+shift+t). One table, both
/// platforms' text -- the hint names the key that actually works.
std::string key_words(std::string_view hint, mayag::Keymap k) {
    const bool mac = k == mayag::Keymap::mac;
    std::string s{hint};
    const auto put = [&](std::string_view tag, std::string_view with) {
        for (std::size_t at; (at = s.find(tag)) != std::string::npos;) s.replace(at, tag.size(), with);
    };
    put("{newtab}", mac ? "\u2318T" : "ctrl+shift+t");
    put("{splitdown}", mac ? "\u2318\u21E7D" : "ctrl+shift+o");
    put("{split}", mac ? "\u2318D" : "ctrl+shift+e");
    put("{arrange}", mac ? "\u2318\u21E7A" : "ctrl+shift+a");
    put("{panefocus}", mac ? "\u2318\u2325 arrows" : "ctrl+alt+arrows");
    put("{cmd}", mac ? "\u2318" : "ctrl");
    put("{alt}", mac ? "\u2325" : "alt+");
    return s;
}

dsl::SettingSpec spec_of(const Row& r, const Config& c, const Config& d, mayag::Keymap keymap = mayag::native_keymap()) {
    dsl::SettingSpec s;
    s.section = r.section;
    s.section_icon = icon_of(r.section, c);
    // five pages, like a preferences window: what you change most comes first
    const std::string_view sec = r.section;
    using I = dsl::Icon;
    if (sec == "font" || sec == "colors" || sec == "window") { s.page = "Appearance"; s.page_icon = I::eye; }
    else if (sec == "cursor" || sec == "motion") { s.page = "Cursor & motion"; s.page_icon = I::sparkles; }
    else if (sec == "scrollback" || sec == "shell") { s.page = "Terminal"; s.page_icon = I::terminal; }
    else if (sec == "tabs" || sec == "panes") { s.page = "Tabs & panes"; s.page_icon = I::layout; }
    else if (sec == "ssh") { s.page = "SSH"; s.page_icon = I::server; }
    else { s.page = "Behaviour"; s.page_icon = I::settings; }
    s.key = r.key;
    // clearer names where a key alone is ambiguous or terse (the file keys stay)
    if (sec == "motion" && std::string_view{r.key} == "blink") s.label = "Blink style";
    if (sec == "motion" && std::string_view{r.key} == "cursor") s.label = "Cursor movement";
    if (sec == "cursor" && std::string_view{r.key} == "style") s.label = "Shape";
    if (sec == "font" && std::string_view{r.key} == "ui") s.label = "Interface font";
    if (sec == "font" && std::string_view{r.key} == "ui_size") s.label = "Interface size";
    if (sec == "font" && std::string_view{r.key} == "family") s.label = "Terminal font";
    if (sec == "font" && std::string_view{r.key} == "size") s.label = "Terminal size";
    if (sec == "font" && std::string_view{r.key} == "ui_follows") s.label = "Scale interface with terminal";
    s.hint = key_words(r.hint, keymap);
    s.kind = r.kind;
    s.value = r.get(c);
    s.lo = r.lo; s.hi = r.hi; s.step = r.step;
    s.decimals = r.decimals;
    s.unit = r.unit;
    s.scale = r.scale;
    if (r.options) s.options = r.options(c);
    const std::string_view key = r.key;
    if (key == "scheme") { s.option_swatches = scheme_swatches(c); s.hint = scheme_hint(c); }
    if (key == "pair") {
        s.label = "Light / dark pair";
        s.option_swatches = scheme_swatches(c);
        s.option_swatches.insert(s.option_swatches.begin(), std::array<std::uint32_t, 8>{0x808080, 0x808080, 0x808080, 0x808080,
                                                                                         0x808080, 0x808080, 0x808080, 0x808080});
        s.hint = pair_hint(c);
    }
    // a typeface menu previews its options in their own faces: the rows on
    // screen borrow preview roles (App::sync_font_previews loads them); the
    // rest set their name in the menu's face until they come into view
    if (std::string_view{r.section} == "font" && (key == "family" || key == "ui")) {
        const auto& names = key == "family" ? c.fonts : c.ui_fonts;
        s.option_families.assign(names.size(), key == "family" ? mayag::FontFamily::mono : mayag::FontFamily::ui);
        for (std::size_t i = 0; i < c.previews.size(); ++i)
            if (c.previews[i].mono == (key == "family") && c.previews[i].index < names.size())
                s.option_families[c.previews[i].index] = preview_role(i);   // slot i holds that row's face
    }
    s.modified = std::fabs(r.get(c) - r.get(d)) > 1e-4f;
    return s;
}

}  // namespace


std::uint64_t settings_key(const Config& c) {
    // every setting's current value, plus the lists a row may offer (fonts)
    std::uint64_t h = 0xCBF29CE484222325ull;
    const auto mix = [&](std::uint64_t v) { h = (h ^ v) * 0x100000001B3ull; };
    for (const auto& r : rows()) {
        const float v = r.get(c);
        std::uint32_t u;
        std::memcpy(&u, &v, 4);
        mix(u);
    }
    for (const auto& f : c.fonts) for (char ch : f) mix(static_cast<unsigned char>(ch));
    for (const auto& f : c.ui_fonts) for (char ch : f) mix(static_cast<unsigned char>(ch));
    for (const auto& p : c.previews) mix(static_cast<std::uint64_t>(p.index) << 1 | (p.mono ? 1u : 0u));
    for (const auto& t : c.themes) {   // the user's themes: the scheme menu lists them, the Theme page edits them
        for (char ch : t.name) mix(static_cast<unsigned char>(ch));
        mix(t.pal.fg); mix(t.pal.bg); mix(t.pal.cursor); mix(t.pal.cursor_text); mix(t.pal.selection); mix(t.pal.selection_fg);
        for (const auto a : t.pal.ansi) mix(a);
    }
    return h;
}

std::vector<dsl::SettingSpec> setting_specs(const Config& c, mayag::Keymap keymap) {
    const Config d{};
    std::vector<dsl::SettingSpec> v;
    v.reserve(rows().size());
    for (const auto& r : rows()) v.push_back(spec_of(r, c, d, keymap));
    // the Theme page: drawn by the app (view/theme_editor.cpp), one row stands for it
    dsl::SettingSpec t;
    t.section = "theme"; t.page = "Theme"; t.page_after = "Appearance"; t.page_icon = dsl::Icon::palette;
    t.key = "editor"; t.label = "Theme";
    t.hint = "every colour of the scheme in use, live; a catalogue scheme becomes a theme of your own as you change it";
    t.kind = Kind::page;
    t.modified = theme_in_use(c) != nullptr;
    v.push_back(std::move(t));
    return v;
}

bool setting_apply(Config& c, const dsl::SettingEdit& e) {
    using Op = dsl::SettingEdit::Op;
    const auto& rs = rows();
    if (e.op == Op::reset_all) {
        Config d{};
        d.shell = c.shell; d.shell_cli = c.shell_cli; d.demo = c.demo; d.url_launcher = c.url_launcher;
        d.font_features = c.font_features;   // only hand.vibe sets it, as it does main.shell
        d.font_fallback = c.font_fallback;
        d.window_geometry = c.window_geometry;
        d.fonts = c.fonts; d.ui_fonts = c.ui_fonts;   // what this machine has: not a setting
        d.themes = c.themes;   // the user's themes are their work, not settings: kept (the scheme goes back to the default)
        d.desktop = c.desktop;   // the desktop's say, not a setting
        c = d;
        return true;
    }
    if (e.index >= rs.size()) return false;
    const Row& r = rs[e.index];
    const float before = r.get(c);
    float v = before;
    switch (e.op) {
        case Op::set: v = e.value; break;
        case Op::step: v = dsl::setting_stepped(spec_of(r, c, Config{}), e.delta); break;
        case Op::reset: v = r.get(Config{}); break;
        default: break;
    }
    if (r.kind == Kind::number) v = std::clamp(v, r.lo, r.hi);
    r.set(c, v);
    return std::fabs(r.get(c) - before) > 1e-6f;
}

// ── window.look: presets over opacity, blur and sheen ────────────────────────────
// Picked to read well over any desktop without tuning: the more the
// desktop shows through, the more it is blurred (sharp detail behind text
// is what makes a translucent terminal hard to read), and the light is
// kept low enough that the paper's own colour still leads.
namespace {
struct LookPreset { float opacity, blur, sheen; };
constexpr std::array<LookPreset, 4> kLooks{{
    {1.00f, 0.0f, 0.00f},    // solid
    {0.80f, 30.0f, 0.60f},   // glass
    {0.90f, 64.0f, 0.35f},   // frosted
    {0.70f, 10.0f, 0.40f},   // clear
}};
constexpr std::array<std::string_view, 5> kLookNames{"solid", "glass", "frosted", "clear", "custom"};
}  // namespace

int Config::look() const noexcept {
    for (std::size_t i = 0; i < kLooks.size(); ++i)
        if (std::fabs(opacity - kLooks[i].opacity) < 0.005f && std::fabs(blur - kLooks[i].blur) < 0.5f &&
            std::fabs(sheen - kLooks[i].sheen) < 0.01f)
            return static_cast<int>(i);
    return static_cast<int>(kLooks.size());   // custom
}

void Config::set_look(int preset) noexcept {
    if (preset < 0 || preset >= static_cast<int>(kLooks.size())) return;   // custom: keep what is set
    const auto& p = kLooks[static_cast<std::size_t>(preset)];
    opacity = p.opacity; blur = p.blur; sheen = p.sheen;
}

std::span<const std::string_view> Config::look_names() noexcept { return kLookNames; }

Config reference_config(Config c) {
    for (std::size_t k = 0; k < presets::all.size(); ++k)
        if (presets::all[k].name == "Atom One Dark") { c.scheme = static_cast<int>(k); break; }
    c.font_look = 0;
    c.cursor_trail = 1.0f;
    c.opacity = 1.0f; c.blur = 0.0f; c.sheen = 0.0f; c.roundness = 1.0f;
    c.tabs_always = true; c.tab_title = TabTitle::smart; c.tab_height = 26.0f; c.tab_colors = false;
    c.copy_on_select = false; c.bell_shake = false;
    return c;
}

Palette palette_of(const Config& c) {
    const std::size_t i = scheme_index(c);
    return i < presets::all.size() ? preset_palette(i) : c.themes[i - presets::all.size()].pal;
}

/// A light scheme: its paper brighter than its text (a scheme's own say, not
/// a fixed cut: a mid-grey paper under dark text is a light scheme).
bool light_paper(std::uint32_t bg, std::uint32_t fg) {
    const auto lum = [](std::uint32_t v) {
        const auto lin = [](std::uint32_t c) {
            const double x = static_cast<double>(c & 255) / 255.0;
            return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * lin(v >> 16) + 0.7152 * lin(v >> 8) + 0.0722 * lin(v);
    };
    return lum(bg) > lum(fg);
}

// ── the user's themes ───────────────────────────────────────────────────────
std::size_t preset_count() { return presets::all.size(); }
std::string_view preset_name(std::size_t i) { return i < presets::all.size() ? presets::all[i].name : std::string_view{}; }

Palette preset_palette(std::size_t i) {
    const auto& p = presets::all[std::min(i, presets::all.size() - 1)];
    Palette out;
    out.fg = p.ink; out.bg = p.paper; out.cursor = p.cursor; out.selection = p.selection;
    out.cursor_text = p.cursor_text == presets::kUnset ? kNoColor : p.cursor_text;
    out.selection_fg = p.selection_fg == presets::kUnset ? kNoColor : p.selection_fg;
    out.light = light_paper(p.paper, p.ink);
    for (int k = 0; k < 16; ++k) out.ansi[k] = p.ansi[static_cast<std::size_t>(k)];
    return out;
}

int preset_find(std::string_view name) {
    const auto low = [](std::string_view v) {
        std::string o;
        for (char ch : v) o.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        return o;
    };
    for (std::size_t k = 0; k < presets::all.size(); ++k)
        if (presets::all[k].name == name) return static_cast<int>(k);
    const std::string want = low(name);
    for (std::size_t k = 0; k < presets::all.size(); ++k)
        if (low(presets::all[k].name) == want) return static_cast<int>(k);
    return -1;
}

std::size_t scheme_in_use(const Config& c) { return scheme_index(c); }
bool pair_in_use(const Config& c) { return pair_active(c); }

bool scheme_is_light(const Config& c, std::size_t i) {
    if (i < presets::all.size()) return light_paper(presets::all[i].paper, presets::all[i].ink);
    const auto& t = c.themes[std::min(i - presets::all.size(), c.themes.size() - 1)];
    return light_paper(t.pal.bg, t.pal.fg);
}

void set_scheme_in_use(Config& c, std::size_t i) {
    if (pair_active(c)) c.scheme_pair = static_cast<int>(i);
    else c.scheme = i == default_scheme() ? -1 : static_cast<int>(i);
}

void remove_theme(Config& c, std::size_t t) {
    if (t >= c.themes.size()) return;
    const int gone = static_cast<int>(presets::all.size() + t);
    const int base = preset_find(c.themes[t].base);   // -1: the default scheme / no pair
    for (int* s : {&c.scheme, &c.scheme_pair}) {
        if (*s == gone) *s = base;
        else if (*s > gone) --*s;
    }
    c.themes.erase(c.themes.begin() + static_cast<std::ptrdiff_t>(t));
}

const UserTheme* theme_in_use(const Config& c) {
    const std::size_t i = scheme_index(c);
    return i < presets::all.size() ? nullptr : &c.themes[i - presets::all.size()];
}
UserTheme* theme_in_use(Config& c) {
    const std::size_t i = scheme_index(c);
    return i < presets::all.size() ? nullptr : &c.themes[i - presets::all.size()];
}

std::string theme_name_free(const Config& c, std::string want) {
    const auto taken = [&](const std::string& n) {
        if (preset_find(n) >= 0) return true;
        return std::ranges::any_of(c.themes, [&](const UserTheme& t) { return t.name == n; });
    };
    if (!taken(want)) return want;
    for (int k = 2;; ++k)
        if (const std::string n = want + " " + std::to_string(k); !taken(n)) return n;
}

UserTheme& theme_to_edit(Config& c) {
    if (UserTheme* t = theme_in_use(c)) return *t;
    const std::size_t i = scheme_index(c);
    UserTheme t{.name = theme_name_free(c, std::string{presets::all[i].name} + " (edited)"), .base = std::string{presets::all[i].name},
            .pal = preset_palette(i)};
    c.themes.push_back(std::move(t));
    set_scheme_in_use(c, presets::all.size() + c.themes.size() - 1);
    return c.themes.back();
}


std::string resolve_font_family(Config& c) {
    // font.family and font.ui name faces, which are found while the window
    // opens: matched here, once they are known
    std::string problems;
    const auto match = [&](std::string& wanted, const std::vector<std::string>& found, int& into, const char* key) {
        if (wanted.empty()) return;
        const std::string val = std::exchange(wanted, {});
        if (val == "default") return;   // saved where no faces were found: nothing was chosen
        const auto f = std::find(found.begin(), found.end(), val);
        if (f == found.end()) { problems += std::string{key} + ": no option \"" + val + "\"\n"; return; }
        into = static_cast<int>(f - found.begin());
    };
    match(c.font_family_wanted, c.fonts, c.font_family, "font.family");
    match(c.ui_font_wanted, c.ui_fonts, c.ui_font, "font.ui");
    return problems;
}

mayag::FontFamily ui_family_of(const Config& c) {
    return c.ui_fonts.empty() ? mayag::FontFamily::ui : kUiRole;
}

std::string term_font_name(const Config& c) {
    if (c.fonts.empty()) return {};
    return c.fonts[static_cast<std::size_t>(std::clamp(c.font_family, 0, static_cast<int>(c.fonts.size()) - 1))];
}
std::string ui_font_name(const Config& c) {
    if (c.ui_fonts.empty()) return {};
    return c.ui_fonts[static_cast<std::size_t>(std::clamp(c.ui_font, 0, static_cast<int>(c.ui_fonts.size()) - 1))];
}

namespace {
/// hand's favourite terminal faces, best first: offered first when installed.
constexpr std::array<std::string_view, 9> kPreferredMono{
    "Lilex Nerd Font Mono", "JetBrainsMono Nerd Font", "JetBrains Mono", "Iosevka", "Berkeley Mono",
    "Geist Mono", "CaskaydiaCove Nerd Font Mono", "Fira Code", "DejaVu Sans Mono"};
constexpr std::array<std::string_view, 5> kPreferredUi{"Inter", "Inter Variable", "Geist", "IBM Plex Sans", "Roboto"};
}  // namespace

void fill_font_lists(Config& c, const std::vector<InstalledFamily>& installed, std::span<const std::string_view> system_ui) {
    // Every family installed, in both menus (a terminal in a proportional
    // face is odd, but it is the user's machine and the user's choice): the
    // preferred ones that are installed first -- the default is the first --
    // then for the terminal the fixed-pitch families, then everything else,
    // each group by name (the database sorts them). The interface prefers the
    // platform's own UI face (SF on a Mac, Segoe on Windows): with none of
    // hand's picks installed, the default was the alphabetically first family
    // -- "Academy Engraved LET" on a stock Mac.
    const auto build = [&](std::span<const std::string_view> first, std::span<const std::string_view> preferred, bool mono_first) {
        std::vector<std::string> out;
        std::vector<bool> taken(installed.size(), false);
        for (const auto& list : {first, preferred})
            for (auto p : list)
                for (std::size_t i = 0; i < installed.size(); ++i)
                    if (!taken[i] && installed[i].name == p) { out.push_back(installed[i].name); taken[i] = true; break; }
        for (int pass = mono_first ? 0 : 1; pass < 2; ++pass)
            for (std::size_t i = 0; i < installed.size(); ++i)
                if (!taken[i] && (pass == 1 || installed[i].monospace)) { out.push_back(installed[i].name); taken[i] = true; }
        return out;
    };
    c.fonts = build({}, kPreferredMono, true);
    c.ui_fonts = build(system_ui, kPreferredUi, false);
    c.font_family = std::clamp(c.font_family, 0, std::max(static_cast<int>(c.fonts.size()) - 1, 0));
    c.ui_font = std::clamp(c.ui_font, 0, std::max(static_cast<int>(c.ui_fonts.size()) - 1, 0));
}

// ── hand.vibe ──────────────────────────────────────────────────────────────
//
//   # hand.vibe -- every key is a setting (ctrl+, edits them live)
//   main { url_launcher firefox }      (absent: the system's opener)
//   font { family "Lilex Nerd Font Mono"  size 13.0  line_height 1.2 }
//   colors { scheme "Aztec Sunset"  bold_is_bright true ... }
//
// The file is GENERATED from the settings table: a row's section is the
// object, its key the field, its kind the VIBE type (number -> float or
// integer, toggle -> boolean, choice/cycle -> the option's name).

std::string config_path() {
    if (const char* x = std::getenv("HAND_CONFIG"); x && *x) return x;
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) return std::string{x} + "/hand/hand.vibe";
    if (const char* x = std::getenv("APPDATA"); x && *x) return std::string{x} + "/hand/hand.vibe";
    if (const char* h = std::getenv("HOME"); h && *h) return std::string{h} + "/.config/hand/hand.vibe";
    return "hand.vibe";
}

namespace {

/// Owns a VibeValue tree.
struct Doc {
    VibeValue* v = nullptr;
    explicit Doc(VibeValue* x) : v(x) {}
    Doc(const Doc&) = delete;
    Doc& operator=(const Doc&) = delete;
    ~Doc() { if (v) vibe_value_free(v); }
};

/// Integral numbers (whole-step rows) are VIBE integers; the rest floats.
bool integral(const Row& r) { return r.decimals == 0 && r.scale == 1.0f && std::fmod(r.step, 1.0f) == 0.0f && r.step >= 1.0f; }

VibeObject* section_of(VibeObject* root, const char* name);

/// "#rrggbb" (or "rrggbb", "#rgb") as 0xRRGGBB; nullopt when it isn't one.
std::optional<std::uint32_t> parse_hex(std::string_view v) {
    if (!v.empty() && v[0] == '#') v.remove_prefix(1);
    if (v.size() != 6 && v.size() != 3) return std::nullopt;
    std::uint32_t x = 0;
    for (char ch : v) {
        const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0) return std::nullopt;
        x = x << 4 | static_cast<std::uint32_t>(d);
    }
    if (v.size() == 3) x = (x >> 8 & 0xF) * 0x110000 | (x >> 4 & 0xF) * 0x1100 | (x & 0xF) * 0x11;
    return x;
}
std::string hex_of(std::uint32_t v) {
    char b[8];
    std::snprintf(b, sizeof b, "#%06x", v & 0xFFFFFFu);
    return b;
}

/// The sixteen ANSI colours by name, as a theme writes the ones it changes.
constexpr std::array<const char*, 16> kAnsiKeys{
    "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white",
    "bright_black", "bright_red", "bright_green", "bright_yellow", "bright_blue", "bright_magenta", "bright_cyan", "bright_white"};

/// A theme copied from a preset by an older hand holds the colours that hand
/// shipped; where the catalogue has since corrected one (presets::stale: an
/// upstream grey black, a selection an older rule derived) and the theme
/// still holds the old colour, it takes the preset's colour now. A colour
/// the user chose is never one of these, so it is never touched.
void migrate_theme(UserTheme& t, int base) {
    if (base < 0) return;
    const Palette now = preset_palette(static_cast<std::size_t>(base));
    for (const auto& st : presets::stale) {
        if (st.preset != base) continue;
        if (st.slot < 16 && t.pal.ansi[st.slot] == st.was) t.pal.ansi[st.slot] = now.ansi[st.slot];
        if (st.slot == 20 && t.pal.selection == st.was) {   // the pair: its text was dropped with it
            t.pal.selection = now.selection;
            if (t.pal.selection_fg == kNoColor) t.pal.selection_fg = now.selection_fg;
        }
    }
}

/// themes { "Name" { base "Dracula"  background "#..."  red "#..." ... } }: the
/// base scheme's colours, then each key the theme sets over them -- so a
/// catalogue fix to the base reaches every colour the theme left alone.
/// `palette [16]` (a whole set, hand-written or from an older hand) still loads.
void load_themes(Config& c, VibeObject* root, std::string& problems) {
    VibeValue* tv = vibe_object_get(root, "themes");
    if (!tv) return;
    if (!vibe_is_object(tv)) { problems += "themes: expected an object { \"Name\" { ... } }\n"; return; }
    VibeObject* to = vibe_value_object(tv);
    for (std::size_t i = 0; i < vibe_object_size(to); ++i) {
        const std::string name = vibe_object_key_at(to, i);
        VibeValue* v = vibe_object_value_at(to, i);
        if (!vibe_is_object(v)) { problems += "themes." + name + ": expected an object { ... }\n"; continue; }
        if (name.empty() || std::ranges::any_of(c.themes, [&](const UserTheme& t) { return t.name == name; })) continue;
        VibeObject* o = vibe_value_object(v);
        UserTheme t{.name = name};
        if (VibeValue* b = vibe_object_get(o, "base"); b && vibe_is_string(b)) t.base = vibe_value_string(b);
        const int bi = t.base.empty() ? -1 : preset_find(t.base);
        if (!t.base.empty() && bi < 0) problems += "themes." + name + ".base: no scheme \"" + t.base + "\" (hand's default colours under it)\n";
        t.pal = bi >= 0 ? preset_palette(static_cast<std::size_t>(bi)) : Palette{};
        const auto colour = [&](const char* key, std::uint32_t& into) {
            VibeValue* x = vibe_object_get(o, key);
            if (!x) return;
            if (vibe_is_string(x) && std::string_view{vibe_value_string(x)} == "auto" && &into != &t.pal.fg && &into != &t.pal.bg) {
                into = kNoColor;   // cursor text: the paper; selection text: its own colour
                return;
            }
            const auto h = vibe_is_string(x) ? parse_hex(vibe_value_string(x)) : std::nullopt;
            if (!h) { problems += "themes." + name + "." + key + ": expected a colour like \"#1e1e2e\"\n"; return; }
            into = *h;
        };
        colour("foreground", t.pal.fg); colour("background", t.pal.bg); colour("cursor", t.pal.cursor);
        colour("cursor_text", t.pal.cursor_text); colour("selection", t.pal.selection); colour("selection_text", t.pal.selection_fg);
        bool whole = false;   // a palette [16] from an older hand: a copy of the base, to migrate
        if (VibeValue* a = vibe_object_get(o, "palette")) {
            VibeArray* arr = vibe_is_array(a) ? vibe_value_array(a) : nullptr;
            if (!arr || vibe_array_size(arr) > 16) problems += "themes." + name + ".palette: expected up to 16 colours [\"#...\" ...]\n";
            else {
                whole = vibe_array_size(arr) == 16;
                for (std::size_t k = 0; k < vibe_array_size(arr); ++k) {
                    VibeValue* x = vibe_array_get(arr, k);
                    if (const auto h = x && vibe_is_string(x) ? parse_hex(vibe_value_string(x)) : std::nullopt) t.pal.ansi[k] = *h;
                    else problems += "themes." + name + ".palette[" + std::to_string(k) + "]: not a colour\n";
                }
            }
        }
        for (std::size_t k = 0; k < kAnsiKeys.size(); ++k) colour(kAnsiKeys[k], t.pal.ansi[k]);
        t.pal.light = light_paper(t.pal.bg, t.pal.fg);
        // a whole palette was written by an older hand (copied from a preset), not picked colour
        // by colour: the colours that hand shipped and the catalogue has since changed follow the
        // catalogue. Saved back as base + changes, so this runs once.
        if (whole) migrate_theme(t, bi);
        c.themes.push_back(std::move(t));
    }
}

/// A theme with a base keeps only what differs from it (the base's own
/// colours follow the catalogue); one without keeps every colour.
void save_themes(const Config& c, VibeObject* root) {
    if (c.themes.empty()) return;
    VibeObject* to = section_of(root, "themes");
    for (const UserTheme& t : c.themes) {
        VibeValue* ov = vibe_value_new_object();
        VibeObject* o = vibe_value_object(ov);
        const int bi = t.base.empty() ? -1 : preset_find(t.base);
        const std::optional<Palette> base = bi >= 0 ? std::optional{preset_palette(static_cast<std::size_t>(bi))} : std::nullopt;
        if (!t.base.empty()) vibe_object_set_string(o, "base", t.base.c_str());
        const auto put = [&](const char* key, std::uint32_t v, std::optional<std::uint32_t> was) {   // unset: "auto"
            if (was && *was == v) return;   // the base's: not written, so it follows the catalogue
            vibe_object_set_string(o, key, v == kNoColor ? "auto" : hex_of(v).c_str());
        };
        const auto of = [&](std::uint32_t Palette::* f) { return base ? std::optional{(*base).*f} : std::nullopt; };
        put("foreground", t.pal.fg, of(&Palette::fg)); put("background", t.pal.bg, of(&Palette::bg));
        put("cursor", t.pal.cursor, of(&Palette::cursor)); put("cursor_text", t.pal.cursor_text, of(&Palette::cursor_text));
        put("selection", t.pal.selection, of(&Palette::selection)); put("selection_text", t.pal.selection_fg, of(&Palette::selection_fg));
        if (base) {
            for (std::size_t k = 0; k < 16; ++k) put(kAnsiKeys[k], t.pal.ansi[k], base->ansi[k]);
        } else {
            VibeValue* av = vibe_value_new_array();
            for (const auto a : t.pal.ansi) vibe_array_push_string(vibe_value_array(av), hex_of(a).c_str());
            vibe_object_set(o, "palette", av);
        }
        vibe_object_set(to, t.name.c_str(), ov);
    }
}

VibeObject* section_of(VibeObject* root, const char* name) {
    if (VibeValue* x = vibe_object_get(root, name); x && vibe_is_object(x)) return vibe_value_object(x);
    VibeValue* o = vibe_value_new_object();
    vibe_object_set(root, name, o);
    return vibe_value_object(o);
}

}  // namespace

std::string config_load(Config& c, const std::string& path) {
    // the rows read and write colors.scheme itself, not the desktop's pick
    struct Neutral {
        Config& c;
        Appearance was;
        ~Neutral() { c.desktop = was; }
    } neutral{c, std::exchange(c.desktop, Appearance::unknown)};
    std::ifstream in{path, std::ios::binary};
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    VibeError err{};
    Doc doc{vibe_parse(text.data(), text.size(), &err)};
    if (!doc.v) {
        std::string msg = "line " + std::to_string(err.line) + ":" + std::to_string(err.column) + ": " +
                          (err.message ? err.message : "syntax error") + " (using defaults)\n";
        vibe_error_free(&err);
        return msg;
    }
    if (!vibe_is_object(doc.v)) return "the file is not a VIBE object\n";
    std::string problems;
    VibeObject* root = vibe_value_object(doc.v);

    // main: launch options
    if (VibeValue* m = vibe_object_get(root, "main"); m && vibe_is_object(m)) {
        VibeObject* mo = vibe_value_object(m);
        if (VibeValue* x = vibe_object_get(mo, "shell"); x && vibe_is_string(x)) c.shell = vibe_value_string(x);
        if (VibeValue* x = vibe_object_get(mo, "url_launcher"); x && vibe_is_string(x)) c.url_launcher = vibe_value_string(x);
    }

    // the user's themes first: colors.scheme may name one
    load_themes(c, root, problems);

    // every table row, by section.key
    const auto& rs = rows();
    WindowGeometry geometry{};
    std::array<bool, 4> geometry_seen{};
    bool geometry_invalid = false;
    for (std::size_t si = 0; si < vibe_object_size(root); ++si) {
        const std::string sec = vibe_object_key_at(root, si);
        VibeValue* sv = vibe_object_value_at(root, si);
        if (sec == "main" || sec == "themes") continue;
        if (!vibe_is_object(sv)) { problems += sec + ": expected an object { ... }\n"; continue; }
        VibeObject* so = vibe_value_object(sv);
        for (std::size_t ki = 0; ki < vibe_object_size(so); ++ki) {
            const std::string key = vibe_object_key_at(so, ki);
            VibeValue* x = vibe_object_value_at(so, ki);
            if (sec == "window" && (key == "x" || key == "y" || key == "width" || key == "height")) {
                const std::size_t gi = key == "x" ? 0u : key == "y" ? 1u : key == "width" ? 2u : 3u;
                double d = 0.0;
                if (vibe_is_integer(x)) d = static_cast<double>(vibe_value_int(x));
                else if (gi >= 2 && vibe_is_float(x)) d = vibe_value_float(x);
                else {
                    problems += "window." + key + ": expected a " + (gi < 2 ? std::string{"whole number"} : std::string{"size"}) + "\n";
                    geometry_invalid = true;
                    continue;
                }
                const double lo = gi == 0 || gi == 1 ? -100000.0 : gi == 2 ? 200.0 : 120.0;
                const double hi = gi < 2 ? 100000.0 : 10000.0;
                if (!std::isfinite(d) || d < lo || d > hi) {
                    problems += "window." + key + ": outside the allowed range\n";
                    geometry_invalid = true;
                    continue;
                }
                if (gi == 0) geometry.x = static_cast<int>(d);
                else if (gi == 1) geometry.y = static_cast<int>(d);
                else if (gi == 2) geometry.width = static_cast<float>(d);
                else geometry.height = static_cast<float>(d);
                geometry_seen[gi] = true;
                continue;
            }
            if (sec == "font" && key == "features") {   // a string, not a table row
                if (!vibe_is_string(x)) { problems += "font.features: expected a string like \"ss01 cv05=2 -calt\"\n"; continue; }
                c.font_features = vibe_value_string(x);
                std::string bad;
                (void)mayag::typo::parse_features(c.font_features, &bad);
                if (!bad.empty()) problems += "font.features: not a feature: " + bad + "\n";
                continue;
            }
            if (sec == "font" && key == "fallback") {   // a string: family names, comma-separated
                if (!vibe_is_string(x)) { problems += "font.fallback: expected a string like \"Symbols Nerd Font Mono, Noto Sans CJK JP\"\n"; continue; }
                c.font_fallback = vibe_value_string(x);
                continue;
            }
            const auto it = std::find_if(rs.begin(), rs.end(), [&](const Row& r) { return sec == r.section && key == r.key; });
            // settings hand no longer has: a hand.vibe written by an older
            // hand still loads without complaint (the next save drops them) --
            // whole sections (the file pane, the editor, ssh) and single keys
            static constexpr std::string_view kRetired[] = {"files", "editor"};
            static constexpr std::string_view kRetiredKeys[] = {"colors.black_is_paper", "colors.quiet_panels"};
            if (it == rs.end() && std::ranges::find(kRetired, sec) != std::end(kRetired)) continue;
            if (it == rs.end() && std::ranges::find(kRetiredKeys, sec + "." + key) != std::end(kRetiredKeys)) continue;
            if (it == rs.end()) { problems += "unknown setting " + sec + "." + key + "\n"; continue; }
            const Row& r = *it;
            const std::string name = sec + "." + key;
            switch (r.kind) {
                case Kind::toggle:
                    if (!vibe_is_boolean(x)) { problems += name + ": expected true or false\n"; continue; }
                    r.set(c, vibe_value_bool(x) ? 1.0f : 0.0f);
                    break;
                case Kind::choice: case Kind::cycle: {
                    if (!vibe_is_string(x)) { problems += name + ": expected a name\n"; continue; }
                    const auto o = r.options ? r.options(c) : std::vector<std::string>{};
                    const std::string val = vibe_value_string(x);
                    // font.family names a face, and the faces are discovered
                    // on a worker while the window opens: keep the name and
                    // resolve it once they are known (resolve_font_family).
                    if (sec == "font" && key == "family" && c.fonts.empty()) { c.font_family_wanted = val; continue; }
                    if (sec == "font" && key == "ui" && c.ui_fonts.empty()) { c.ui_font_wanted = val; continue; }
                    const auto f = std::find(o.begin(), o.end(), val);
                    if (f == o.end()) { problems += name + ": no option \"" + val + "\"\n"; continue; }
                    r.set(c, static_cast<float>(f - o.begin()));
                    break;
                }
                default: {
                    double d = 0.0;
                    if (vibe_is_integer(x)) d = static_cast<double>(vibe_value_int(x));
                    else if (vibe_is_float(x)) d = vibe_value_float(x);
                    else { problems += name + ": expected a number\n"; continue; }
                    const float v = static_cast<float>(d);
                    if (v < r.lo || v > r.hi) problems += name + ": " + std::to_string(v) + " clamped to range\n";
                    r.set(c, std::clamp(v, r.lo, r.hi));
                }
            }
        }
    }
    if (std::ranges::any_of(geometry_seen, [](bool seen) { return seen; }) && !geometry_invalid) {
        if (std::ranges::all_of(geometry_seen, [](bool seen) { return seen; })) c.window_geometry = geometry;
        else problems += "window.geometry: expected x, y, width, and height together\n";
    }
    return problems;
}

bool config_save(const Config& given, const std::string& path) {
    namespace fs = std::filesystem;
    Config c = given;
    c.desktop = Appearance::unknown;   // colors.scheme and colors.pair as set, not as the desktop picks between them
    std::error_code ec;
    fs::create_directories(fs::path{path}.parent_path(), ec);
    Doc doc{vibe_value_new_object()};
    VibeObject* root = vibe_value_object(doc.v);
    VibeObject* main = section_of(root, "main");
    if (!c.shell.empty()) vibe_object_set_string(main, "shell", c.shell.c_str());
    if (!c.url_launcher.empty()) vibe_object_set_string(main, "url_launcher", c.url_launcher.c_str());
    for (const auto& r : rows()) {
        VibeObject* so = section_of(root, r.section);
        const float v = r.get(c);
        switch (r.kind) {
            case Kind::toggle: vibe_object_set_bool(so, r.key, v > 0.5f); break;
            case Kind::choice: case Kind::cycle: {
                const auto o = r.options ? r.options(c) : std::vector<std::string>{};
                const auto i = static_cast<std::size_t>(std::max(v, 0.0f));
                vibe_object_set_string(so, r.key, i < o.size() ? o[i].c_str() : "");
                break;
            }
            default:
                if (integral(r)) vibe_object_set_int(so, r.key, static_cast<std::int64_t>(std::lround(v)));
                else vibe_object_set_float(so, r.key, std::round(static_cast<double>(v) * 1000.0) / 1000.0);
        }
    }
    if (!c.font_features.empty()) vibe_object_set_string(section_of(root, "font"), "features", c.font_features.c_str());
    if (!c.font_fallback.empty()) vibe_object_set_string(section_of(root, "font"), "fallback", c.font_fallback.c_str());
    if (c.window_geometry) {
        VibeObject* window = section_of(root, "window");
        vibe_object_set_int(window, "x", c.window_geometry->x);
        vibe_object_set_int(window, "y", c.window_geometry->y);
        vibe_object_set_float(window, "width", std::round(static_cast<double>(c.window_geometry->width) * 1000.0) / 1000.0);
        vibe_object_set_float(window, "height", std::round(static_cast<double>(c.window_geometry->height) * 1000.0) / 1000.0);
    }
    save_themes(c, root);
    char* body = vibe_emit(doc.v);
    if (!body) return false;
    const std::string text = std::string{"# hand.vibe -- every key is a setting; ctrl+, edits them live.\n"
                                         "# Format: VIBE (https://github.com/1ay1/vibe). Unknown keys are reported, not fatal.\n\n"} + body;
    vibe_free(body);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out{tmp, std::ios::binary};
        out << text;
        if (!out) return false;
    }
    fs::rename(tmp, path, ec);   // atomic replacement on POSIX
    if (!ec) return true;
    // Windows does not replace an existing destination with rename(). Keep
    // the old config recoverable while installing the new one there.
    ec.clear();
    const std::string backup = path + ".bak";
    fs::remove(backup, ec);
    ec.clear();
    fs::rename(path, backup, ec);
    if (ec) return false;
    fs::rename(tmp, path, ec);
    if (ec) {
        std::error_code restore;
        fs::rename(backup, path, restore);
        return false;
    }
    fs::remove(backup, ec);
    return true;
}

}  // namespace hand

// hand::theme — a scheme pasted from another terminal, and a theme copied
// out as hand.vibe writes it (theme.hpp: parse_scheme, to_vibe).
//
// One reader for every format: each line is a key and a colour, the key
// read in its section (Alacritty's [colors.bright], a YAML parent, an
// iTerm2 <key>), and looked up in one table of everything the formats call
// a colour. Two formats are not lines: an .itermcolors plist (a colour is a
// dict of components after its key) and base16 (sixteen bases mapped onto
// the ANSI slots by base16-shell's table).

#include <hand/config/config.hpp>
#include <hand/config/theme.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hand::theme {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

/// Lowercase letters and digits only: "Bright Black" / bright_black / brightBlack -> brightblack.
std::string norm(std::string_view s) {
    std::string o;
    for (const char ch : s)
        if (std::isalnum(static_cast<unsigned char>(ch))) o.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    return o;
}

int hexd(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
std::optional<std::uint32_t> hex_run(std::string_view s, std::size_t n) {   // exactly n hex digits
    if (s.size() < n) return std::nullopt;
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const int d = hexd(s[i]);
        if (d < 0) return std::nullopt;
        v = v << 4 | static_cast<std::uint32_t>(d);
    }
    if (s.size() > n && hexd(s[n]) >= 0) return std::nullopt;   // longer: not this
    return v;
}

/// The first colour in `v`: #rrggbb, #rgb, 0xrrggbb, rgb:rr/gg/bb, or a bare
/// six-digit hex (Ghostty). `at` gets where it ended.
std::optional<std::uint32_t> colour_in(std::string_view v, std::size_t* at = nullptr) {
    for (std::size_t i = 0; i < v.size(); ++i) {
        const auto done = [&](std::size_t end, std::uint32_t c) { if (at) *at = end; return std::optional{c}; };
        const bool edge = i == 0 || !std::isalnum(static_cast<unsigned char>(v[i - 1]));
        if (v[i] == '#') {
            if (const auto c = hex_run(v.substr(i + 1), 6)) return done(i + 7, *c);
            if (const auto c = hex_run(v.substr(i + 1), 8)) return done(i + 9, *c >> 8);   // #rrggbbaa
            if (const auto c = hex_run(v.substr(i + 1), 3))
                return done(i + 4, (*c >> 8 & 15) * 0x110000 | (*c >> 4 & 15) * 0x1100 | (*c & 15) * 0x11);
        }
        if (edge && v[i] == '0' && i + 1 < v.size() && (v[i + 1] == 'x' || v[i + 1] == 'X'))
            if (const auto c = hex_run(v.substr(i + 2), 6)) return done(i + 8, *c);
        if (edge && v.substr(i).starts_with("rgb:")) {
            unsigned r = 0, g = 0, b = 0;
            int n = 0;
            if (std::sscanf(std::string{v.substr(i + 4, 16)}.c_str(), "%x/%x/%x%n", &r, &g, &b, &n) == 3 && n > 0) {
                const std::size_t w = (static_cast<std::size_t>(n) - 2) / 3;   // digits per channel
                const auto scale = [&](unsigned x) { return w <= 2 ? x * 255 / ((1u << (4 * w)) - 1) : x >> (4 * (w - 2)); };
                return done(i + 4 + static_cast<std::size_t>(n), (scale(r) & 255) << 16 | (scale(g) & 255) << 8 | (scale(b) & 255));
            }
        }
        if (edge) {   // a bare rrggbb, on its own (Ghostty, TOML 'rrggbb')
            const std::size_t end = i + 6;
            const bool own = end <= v.size() && (end == v.size() || !std::isalnum(static_cast<unsigned char>(v[end])));
            if (own)
                if (const auto c = hex_run(v.substr(i), 6); c && std::any_of(v.begin() + static_cast<std::ptrdiff_t>(i),
                                                                              v.begin() + static_cast<std::ptrdiff_t>(end),
                                                                              [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)); }))
                    return done(end, *c);
        }
    }
    return std::nullopt;
}

constexpr std::array<std::string_view, 8> kNames{"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white"};

/// A key (normalised, with its section in front when it has one) as a slot;
/// -1 when it names no colour, -2 when it names one hand leaves alone.
int slot_of(const std::string& key) {
    static const std::vector<std::pair<std::string_view, int>> kKeys = {
        {"background", kBg}, {"bg", kBg}, {"backgroundcolor", kBg}, {"primarybackground", kBg}, {"colorsprimarybackground", kBg},
        {"foreground", kFg}, {"fg", kFg}, {"foregroundcolor", kFg}, {"primaryforeground", kFg}, {"colorsprimaryforeground", kFg},
        {"cursor", kCursor}, {"cursorcolor", kCursor}, {"cursorcursor", kCursor}, {"colorscursorcursor", kCursor},
        {"cursorbg", kCursor}, {"cursorbackground", kCursor},
        {"cursortext", kCursorText}, {"cursortextcolor", kCursorText}, {"cursorforeground", kCursorText}, {"cursorfg", kCursorText},
        {"colorscursortext", kCursorText},
        {"selection", kSelection}, {"selectionbackground", kSelection}, {"selectionbg", kSelection}, {"selectioncolor", kSelection},
        {"colorsselectionbackground", kSelection},
        {"selectiontext", kSelectionText}, {"selectionforeground", kSelectionText}, {"selectionfg", kSelectionText},
        {"selectedtextcolor", kSelectionText}, {"colorsselectiontext", kSelectionText},
    };
    for (const auto& [k, s] : kKeys)
        if (key == k) return s;
    // color0..color15 (kitty, Xresources), ansi0color.. (iTerm2), palette0..
    for (const std::string_view pre : {"color", "ansi", "palette", "regular", "colour"})
        if (key.starts_with(pre)) {
            std::string_view rest = std::string_view{key}.substr(pre.size());
            if (rest.ends_with("color")) rest.remove_suffix(5);
            int n = 0;
            if (rest.empty() || rest.size() > 2 || !std::all_of(rest.begin(), rest.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
                continue;
            for (const char c : rest) n = n * 10 + (c - '0');
            return n < 16 ? n : -1;
        }
    // names: black..white (and purple), in normal / bright / dim sections or with a bright prefix
    std::string_view k = key;
    for (const std::string_view sec : {"colors", "terminal"})
        if (k.starts_with(sec)) k.remove_prefix(sec.size());
    int base = 0;
    if (k.starts_with("normal")) k.remove_prefix(6);
    else if (k.starts_with("bright")) { k.remove_prefix(6); base = 8; }
    else if (k.starts_with("light")) { k.remove_prefix(5); base = 8; }
    else if (k.starts_with("dim")) return -2;   // Alacritty's dim colours: hand derives its own (and they are not the normals)
    for (std::size_t i = 0; i < kNames.size(); ++i)
        if (k == kNames[i] || (i == 5 && k == "purple")) return base + static_cast<int>(i);
    return -1;
}

struct Found {
    std::array<std::optional<std::uint32_t>, kSlots> slot{};
    std::array<std::optional<std::uint32_t>, 16> base16{};
    std::string name;
    int hits = 0;
    void put(int s, std::uint32_t c) {
        if (s < 0 || s >= kSlots) return;
        if (!slot[static_cast<std::size_t>(s)]) ++hits;
        slot[static_cast<std::size_t>(s)] = c;
    }
};

/// An .itermcolors plist: <key>Ansi 0 Color</key><dict> ... components ... </dict>.
bool read_plist(std::string_view t, Found& f) {
    if (t.find("<plist") == std::string_view::npos && t.find("<dict>") == std::string_view::npos) return false;
    std::size_t at = 0;
    while ((at = t.find("<key>", at)) != std::string_view::npos) {
        const std::size_t end = t.find("</key>", at);
        if (end == std::string_view::npos) break;
        const std::string key = norm(t.substr(at + 5, end - at - 5));
        at = end + 6;
        const std::size_t open = t.find_first_not_of(" \t\r\n", at);
        if (open == std::string_view::npos || !t.substr(open).starts_with("<dict>")) continue;
        const std::size_t close = t.find("</dict>", open);
        if (close == std::string_view::npos) break;
        const std::string_view dict = t.substr(open, close - open);
        double rgb[3] = {-1, -1, -1};
        static constexpr std::string_view kComp[3] = {"Red Component", "Green Component", "Blue Component"};
        for (int c = 0; c < 3; ++c) {
            const std::size_t k = dict.find(kComp[c]);
            if (k == std::string_view::npos) continue;
            const std::size_t r = dict.find("<real>", k);
            if (r == std::string_view::npos) continue;
            rgb[c] = std::strtod(std::string{dict.substr(r + 6, 32)}.c_str(), nullptr);
        }
        if (rgb[0] >= 0 && rgb[1] >= 0 && rgb[2] >= 0) {
            // iTerm2 writes each colour in its space: sRGB, Display P3 or "Calibrated". P3 goes to
            // sRGB through linear light; Calibrated is read as sRGB, as iTerm2-Color-Schemes does
            // for every other terminal's copy (so a pasted file matches them and hand's catalogue)
            std::string_view space = "sRGB";
            if (const std::size_t k = dict.find("Color Space"); k != std::string_view::npos)
                if (const std::size_t s0 = dict.find("<string>", k); s0 != std::string_view::npos)
                    space = trim(dict.substr(s0 + 8, dict.find("</string>", s0) - s0 - 8));
            if (space == "P3") {
                const auto lin = [](double x) { return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4); };
                const double r = lin(rgb[0]), g = lin(rgb[1]), b = lin(rgb[2]);
                const double o[3] = {1.22494018 * r - 0.22469880 * g - 0.00012973 * b,
                                     -0.04205631 * r + 1.04203282 * g - 0.00000601 * b,
                                     -0.01963755 * r - 0.07862814 * g + 1.09826365 * b};
                for (int c = 0; c < 3; ++c) {
                    const double x = std::clamp(o[c], 0.0, 1.0);
                    rgb[c] = x <= 0.0031308 ? x * 12.92 : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
                }
            }
            const auto byte = [](double x) { return static_cast<std::uint32_t>(std::lround(std::clamp(x, 0.0, 1.0) * 255.0)); };
            f.put(slot_of(key), byte(rgb[0]) << 16 | byte(rgb[1]) << 8 | byte(rgb[2]));
        }
        at = close;
    }
    return f.hits > 0;
}

/// Every other format, a line at a time.
void read_lines(std::string_view t, Found& f) {
    std::vector<std::pair<int, std::string>> parents;   // YAML: indent and key of the open mappings
    std::string section;                                 // TOML: [colors.bright] -> colorsbright
    bool in_palette = false;                             // hand.vibe's palette [ ... ] across lines
    int next_index = 0;
    while (!t.empty()) {
        const std::size_t nl = t.find('\n');
        std::string_view line = t.substr(0, nl);
        t = nl == std::string_view::npos ? std::string_view{} : t.substr(nl + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const std::size_t indent = line.find_first_not_of(" \t");
        line = trim(line);
        if (line.empty() || line.starts_with("//") || line.starts_with("!") || line.starts_with(";")) continue;
        if (line.starts_with("## name:")) {   // kitty's theme files: ## name: Tokyo Night
            if (f.name.empty()) f.name = std::string{trim(line.substr(8))};
            continue;
        }
        if (line.front() == '"' && line.back() == '{') {   // hand.vibe: "Name" {
            std::string n;
            for (std::size_t i = 1; i < line.size() && line[i] != '"'; ++i) {
                if (line[i] == '\\' && i + 1 < line.size()) ++i;
                n.push_back(line[i]);
            }
            if (f.name.empty()) f.name = std::move(n);
            continue;
        }
        if (line.starts_with("#") && !colour_in(line.substr(0, 9)).has_value()) continue;   // a comment, not a "#rrggbb" list line
        if (in_palette) {   // more of hand.vibe's palette [ ... ]
            std::size_t used = 0;
            for (std::string_view rest = line; next_index < 16;) {
                const auto c = colour_in(rest, &used);
                if (!c) break;
                f.put(next_index++, *c);
                rest = rest.substr(used);
            }
            if (line.find(']') != std::string_view::npos) in_palette = false;
            continue;
        }
        if (line.front() == '[' && line.back() == ']' && line.find('=') == std::string_view::npos) {   // TOML table
            section = norm(line);
            parents.clear();
            continue;
        }
        // the key: up to ':' or '=' (Xresources *.color0:, TOML, YAML, JSON, Ghostty), else the first word (kitty, vibe)
        std::size_t sep = line.find_first_of(":=");
        const std::size_t space = line.find_first_of(" \t");
        if (sep != std::string_view::npos && space != std::string_view::npos && space < sep) {
            // "palette = 0=#..." keeps '='; "foreground #fff" is kitty's
            if (trim(line.substr(space, sep - space)).empty()) {}
            else sep = std::string_view::npos;
        }
        std::string_view key_raw = sep == std::string_view::npos ? line.substr(0, space) : line.substr(0, sep);
        std::string_view value = sep == std::string_view::npos ? (space == std::string_view::npos ? std::string_view{} : line.substr(space))
                                                               : line.substr(sep + 1);
        if (const std::size_t dot = key_raw.rfind('.'); dot != std::string_view::npos && key_raw.front() == '*')
            key_raw = key_raw.substr(dot + 1);   // Xresources *.color0 / URxvt*color0
        else if (const std::size_t star = key_raw.rfind('*'); star != std::string_view::npos)
            key_raw = key_raw.substr(star + 1);
        std::string key = norm(key_raw);
        if (key.empty()) continue;
        // YAML: a key with nothing after it opens a mapping
        const int ind = indent == std::string_view::npos ? 0 : static_cast<int>(indent);
        while (!parents.empty() && parents.back().first >= ind) parents.pop_back();
        const std::string_view v = trim(value);
        if (v.empty() || v == "{") {
            parents.emplace_back(ind, key);
            continue;
        }
        if (key == "name" || key == "schemename" || key == "scheme") {   // the scheme's own name (WT, base16, vibe)
            std::string_view n = v;
            while (!n.empty() && (n.back() == ',' || n.back() == '"' || n.back() == '\'')) n.remove_suffix(1);
            while (!n.empty() && (n.front() == '"' || n.front() == '\'')) n.remove_prefix(1);
            if (f.name.empty() && !n.empty() && !colour_in(n)) f.name = std::string{n};
            continue;
        }
        if (key == "palette") {
            if (const std::size_t eq = v.find('='); eq != std::string_view::npos && v.front() != '[') {   // Ghostty: palette = 3=#rrggbb
                const int n = std::atoi(std::string{v.substr(0, eq)}.c_str());
                if (const auto c = colour_in(v.substr(eq + 1)); c && n >= 0 && n < 16) f.put(n, *c);
                continue;
            }
            if (v.front() == '[') {   // hand.vibe / a JSON array
                next_index = 0;
                std::size_t used = 0;
                for (std::string_view rest = v; next_index < 16;) {
                    const auto c = colour_in(rest, &used);
                    if (!c) break;
                    f.put(next_index++, *c);
                    rest = rest.substr(used);
                }
                in_palette = v.find(']') == std::string_view::npos;
                continue;
            }
        }
        auto c = colour_in(v);
        if (!c) {   // a bare rrggbb as the whole value (Ghostty: background = ffffff)
            std::string_view w = v;
            while (!w.empty() && (w.back() == ',' || w.back() == '"' || w.back() == '\'')) w.remove_suffix(1);
            while (!w.empty() && (w.front() == '"' || w.front() == '\'')) w.remove_prefix(1);
            if (w.size() == 6) c = hex_run(w, 6);
        }
        if (!c) continue;
        if (key.size() == 6 && key.starts_with("base") && hexd(key[4]) >= 0 && hexd(key[5]) >= 0) {   // base16: base00..base0F
            f.base16[static_cast<std::size_t>(hexd(key[4]) * 16 + hexd(key[5])) & 15] = *c;
            continue;
        }
        // in a section: its own name for the key (Alacritty's [colors.bright] black); a bare key only
        // in a section that is just a wrapper (themes { }, colors:), never in [colors.hints.start] and the like
        std::string scoped = section;
        bool wrapper = section.empty() || section == "colors" || section == "theme" || section == "themes";
        for (const auto& [_, p] : parents) {
            scoped += p;
            wrapper = wrapper && (p == "colors" || p == "theme" || p == "themes" || p == "colorscheme");
        }
        int s = scoped.empty() ? -1 : slot_of(scoped + key);
        if (s == -1 && wrapper) s = slot_of(key);
        f.put(s, *c);
    }
}

std::uint32_t blend(std::uint32_t a, std::uint32_t b, float t) {
    std::uint32_t o = 0;
    for (int sh : {16, 8, 0}) {
        const float x = static_cast<float>(a >> sh & 255) * (1.0f - t) + static_cast<float>(b >> sh & 255) * t;
        o |= static_cast<std::uint32_t>(std::lround(x)) << sh;
    }
    return o;
}

}  // namespace

std::optional<Imported> parse_scheme(std::string_view text) {
    Found f;
    std::string format = "colour list";
    if (read_plist(text, f)) format = "iTerm2";
    else {
        read_lines(text, f);
        const bool b16 = std::count_if(f.base16.begin(), f.base16.end(), [](const auto& x) { return x.has_value(); }) == 16;
        if (b16 && f.hits < 8) {   // base16-shell's mapping
            static constexpr int kMap[16] = {0x0, 0x8, 0xB, 0xA, 0xD, 0xE, 0xC, 0x5, 0x3, 0x8, 0xB, 0xA, 0xD, 0xE, 0xC, 0x7};
            for (int i = 0; i < 16; ++i) f.put(i, *f.base16[static_cast<std::size_t>(kMap[i])]);
            f.put(kBg, *f.base16[0x0]);
            f.put(kFg, *f.base16[0x5]);
            f.put(kCursor, *f.base16[0x5]);
            f.put(kSelection, *f.base16[0x2]);
            format = "base16";
        } else if (text.find("[colors") != std::string_view::npos) format = "Alacritty";
        else if (text.find("palette =") != std::string_view::npos || text.find("palette=") != std::string_view::npos) format = "Ghostty";
        else if (text.find("themes {") != std::string_view::npos || text.find("themes{") != std::string_view::npos) format = "hand.vibe";
        else if (text.find("\"brightBlack\"") != std::string_view::npos) format = "Windows Terminal";
        else if (text.find("*.color") != std::string_view::npos || text.find("*color") != std::string_view::npos) format = "Xresources";
        else if (text.find("colors:") != std::string_view::npos) format = "Alacritty";
        else if (text.find("color0 ") != std::string_view::npos || text.find("selection_background") != std::string_view::npos) format = "kitty";
    }
    const auto& s = f.slot;
    // the least a scheme is: its paper, its text and the eight normal colours
    if (!s[kBg] || !s[kFg]) return std::nullopt;
    for (int i = 0; i < 8; ++i)
        if (!s[static_cast<std::size_t>(i)]) return std::nullopt;
    Imported out;
    Palette& p = out.pal;
    p.bg = *s[kBg];
    p.fg = *s[kFg];
    for (int i = 0; i < 16; ++i) {
        const auto& v = s[static_cast<std::size_t>(i)];
        p.ansi[i] = v ? *v : *s[static_cast<std::size_t>(i - 8)];   // no brights: the normals
    }
    p.cursor = s[kCursor].value_or(p.fg);
    p.cursor_text = s[kCursorText].value_or(kNoColor);
    p.selection = s[kSelection].value_or(blend(p.bg, p.fg, 0.25f));
    p.selection_fg = s[kSelectionText].value_or(kNoColor);
    settle(p);
    out.name = f.name;
    out.format = format;
    return out;
}

std::string to_vibe(std::string_view name, std::string_view base, const Palette& p) {
    const auto hex = [](std::uint32_t v) {
        char b[12];
        std::snprintf(b, sizeof b, "\"#%06x\"", v & 0xFFFFFFu);
        return std::string{b};
    };
    const auto opt = [&](std::uint32_t v) { return v == kNoColor ? std::string{"auto"} : hex(v); };
    std::string q;   // the name, quoted (a " in it escaped)
    for (const char ch : name) { if (ch == '"' || ch == '\\') q.push_back('\\'); q.push_back(ch); }
    std::string o = "themes {\n  \"" + q + "\" {\n";
    if (!base.empty()) o += "    base \"" + std::string{base} + "\"\n";
    o += "    foreground " + hex(p.fg) + "\n";
    o += "    background " + hex(p.bg) + "\n";
    o += "    cursor " + hex(p.cursor) + "\n";
    o += "    cursor_text " + opt(p.cursor_text) + "\n";
    o += "    selection " + hex(p.selection) + "\n";
    o += "    selection_text " + opt(p.selection_fg) + "\n";
    o += "    palette [";
    for (int i = 0; i < 16; ++i) o += (i == 8 ? "\n             " : i ? " " : "") + hex(p.ansi[i]);
    o += "]\n  }\n}\n";
    return o;
}

}  // namespace hand::theme

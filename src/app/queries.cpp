// hand::app::detail — queries over the model, and small shared mechanics.

#include "detail.hpp"


#include <mayag/widget/terminal/window.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace hand::detail {

using namespace mayag;
using namespace mayag::dsl;

/// Where the terminal area starts (the strip may sit above it or below it;
/// the corner band, when the window's own buttons show, is always above) --
/// and the focused pane, in it.
float area_top(const Model& m) { return (m.cfg.tab_bottom ? 0.0f : m.strip_h()) + corner_band(m); }
float term_top(const Model& m) { return area_top(m) + m.pane.origin.y; }
float term_left(const Model& m) { return m.pane.origin.x; }
bool in_strip(const Model& m, float y) {
    return m.cfg.tab_bottom ? y >= m.win.y - m.strip_h() : y < m.strip_h();
}
bool in_strip(const Model& m, Vec2 p) { return in_strip(m, p.y); }

/// The foreground process of a session's shell, as the last probe found it.
const std::string& fg_process(const Session& se) { return se.proc; }

const kept::Row* kept_row(const Model& m, const Session& se) {
    if (se.kept_tab == 0) return nullptr;
    const auto l = m.ssh.listed.find(se.kept_address);
    if (l == m.ssh.listed.end()) return nullptr;
    const auto r = std::ranges::find_if(l->second, [&](const kept::Row& k) { return k.id == se.kept_tab; });
    return r == l->second.end() ? nullptr : &*r;
}

std::string cwd_of(const Model& m, const Session& se) {
    std::string c = se.term ? se.term->cwd() : std::string{};
    // an `ssh` typed in it: the far shell's folder is no path here
    if (const std::string h = se.term ? se.term->cwd_host() : std::string{}; !h.empty() && h != "localhost" && h != m.env.host_name)
        c.clear();
    return c.empty() ? se.proc_cwd : c;
}

const Session* terminal_of(const Model&, const Session& se) { return se.page() ? nullptr : &se; }
Session* terminal_of(Model&, Session& se) { return se.page() ? nullptr : &se; }


/// The minimap maps the normal screen's history: a full-screen app (the
/// alternate screen: vim, htop, cmatrix) owns the whole window and gets none.
/// The command whose output is under the top of the view, when the sticky header applies.
std::optional<Term::Command> sticky_of(const Model& m) {
    const Session& se = m.tab();
    if (!se.term || !m.cfg.shell_marks || se.term->alt_screen()) return std::nullopt;
    if (!(se.scroll_d > 0.01f || se.term->scroll_offset() > 0)) return std::nullopt;
    return se.term->command_at_top();
}


/// "12.3s", "4m05s", "1h02m"
std::string pretty_ms(std::int64_t ms) {
    char b[32];
    const double s = static_cast<double>(ms) / 1000.0;
    if (s < 60.0) std::snprintf(b, sizeof b, "%.1fs", s);
    else if (s < 3600.0) std::snprintf(b, sizeof b, "%dm%02ds", static_cast<int>(s / 60), static_cast<int>(s) % 60);
    else std::snprintf(b, sizeof b, "%dh%02dm", static_cast<int>(s / 3600), static_cast<int>(s / 60) % 60);
    return b;
}

/// A path for a header: $HOME as ~, long ones keep their last two parts.
std::string short_path(const Model& m, std::string p) {
    if (const std::string& h = m.env.home; !h.empty() && p.rfind(h, 0) == 0) p = "~" + p.substr(h.size());
    int slashes = 0;
    for (char ch : p) slashes += ch == '/';
    if (p.size() > 28 && slashes > 2) {
        const auto b = p.rfind('/', p.rfind('/') - 1);
        p = "\u2026" + p.substr(b);
    }
    return p;
}


// ── confirmation: what is risky, what is running ─────────────────────────


/// Does this pasted line deserve a second look?
Risk risk_of(const std::string& l) {
    for (unsigned char ch : l)
        if ((ch < 0x20 && ch != '\t') || ch == 0x7F) return {true, "control chars"};
    const auto has = [&](const char* w) { return l.find(w) != std::string::npos; };
    const auto word = [&](const char* w) {   // at the start, or after a separator
        const std::string ws = w;
        for (std::size_t p = l.find(ws); p != std::string::npos; p = l.find(ws, p + 1))
            if ((p == 0 || std::string_view{" ;&|("}.find(l[p - 1]) != std::string_view::npos) &&
                (p + ws.size() == l.size() || l[p + ws.size()] == ' '))
                return true;
        return false;
    };
    if (word("sudo") || word("doas") || word("su")) return {true, "root"};
    if ((word("rm") && (has(" -rf") || has(" -fr") || has(" -r ") || has(" -R"))) || word("shred")) return {true, "deletes"};
    if ((has("curl ") || has("wget ")) && (has("| sh") || has("|sh") || has("| bash") || has("|bash"))) return {true, "runs a download"};
    if (has("mkfs") || has("dd if=") || has("of=/dev/") || has("> /dev/sd") || has("> /dev/nvme")) return {true, "writes a disk"};
    if (has(":(){") || has(":() {")) return {true, "fork bomb"};
    if (has("chmod -R 777") || has("chown -R")) return {true, "permissions"};
    if (word("git") && has(" push") && (has(" --force") || has(" -f"))) return {true, "force push"};
    if (word("shutdown") || word("reboot") || word("poweroff")) return {true, "power"};
    return {};
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : text) {
        if (ch == '\n') { if (!cur.empty() && cur.back() == '\r') cur.pop_back(); out.push_back(cur); cur.clear(); }
        else cur.push_back(ch);
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool is_shell(const std::string& p) {
    return p.empty() || p == "fish" || p == "zsh" || p == "bash" || p == "sh" || p == "dash" || p == "nu" || p == "xonsh" || p == "ksh";
}

/// What a tab is busy with ("" = just a prompt), and for how long.
std::string busy_of(const Model& m, const Session& se, std::string* elapsed) {
    if (se.page()) return {};
    if (!se.term) return {};
    std::string what;
    for (const auto& c : se.term->commands()) {   // shell integration knows exactly
        if (c.ran && !c.finished) {
            what = se.term->command_text(c);
            if (elapsed && c.start_ms > 0) *elapsed = pretty_ms(std::max<std::int64_t>(m.wall_ms - c.start_ms, 0));
        }
    }
    const std::string& proc = se.proc;
    if (what.empty() && !is_shell(proc)) what = proc;   // without integration: the foreground program
    return what;
}

bool minimap_on(const Model& m) { return m.cfg.minimap && m.tab().term && !m.tab().term->alt_screen(); }

void pace_minimap(Model& m, Session& se) {
    // A map of a long history is thousands of bars, and every line of output
    // moves them all: rebuilt for each, it was a quarter of a scrolling
    // frame and a seventh of a typed character's. So output brings it up to
    // date at most every kMapEvery ms, and what arrives between is drawn
    // with the map as it was; MapDue (App::subscribe) draws it once the
    // output has stopped. A lone key's echo still carries its own.
    // (A quarter of a second: a map of text that flies by is read no finer,
    // and at a tenth the map alone was a third of what a stream cost.)
    constexpr std::int64_t kMapEvery = 250;
    const bool due = se.map_ms < 0 || m.wall_ms - se.map_ms >= kMapEvery;
    se.map_held = !due && m.env.real_time && &se == &m.tab() && minimap_on(m);
    if (due) se.map_ms = m.wall_ms;
}

float minimap_w(const Model& m) { return minimap_on(m) ? std::max(m.minimap.width, mm_rest(m.cfg)) : 0.0f; }

bool corner_buttons(const Model& m) { return !m.cfg.decorations && m.strip.t <= 0.0f; }

float corner_band(const Model& m) {
    if (m.cfg.decorations) return 0.0f;   // the system's title bar has them
    // tall enough that the first row clears the buttons (the padding counts),
    // and easing out as the strip eases in, so the grid never jumps
    const float full = std::max(0.0f, corner_controls_size(CornerControlsProps{}).y + 4.0f - m.cfg.padding);
    return std::round(full * (1.0f - std::clamp(m.strip.t, 0.0f, 1.0f)));
}

CornerControlsProps corner_props(const Model& m) {
    return {.width = m.win.x, .right_inset = minimap_w(m), .left = true};
}

bool in_corner(const Model& m, Vec2 p) {
    if (!corner_buttons(m)) return false;
    const auto cp = corner_props(m);
    const Vec2 sz = corner_controls_size(cp);
    const float x0 = corner_controls_x(cp);
    return p.y >= 0.0f && p.y < sz.y && p.x >= x0 && p.x < x0 + sz.x;
}

/// The live tail shows while you read history and the live screen's bottom is
/// off screen, and stays until that bottom is back in view ABOVE the tail (its
/// own rows of margin): an inline TUI whose UI grows and shrinks (its cursor
/// going in and out of view) used to slide it in and out with every repaint.
bool tail_wanted(const Model& m) {
    const Session& se = m.tab();
    if (!se.term || m.cfg.live_tail < 1.0f || se.term->alt_screen() || se.term->scroll_offset() <= 0) return false;
    const std::int64_t margin = se.tail_t > 0.0f ? static_cast<std::int64_t>(m.cfg.live_tail) : 0;
    return se.term->view_to_abs(se.term->rows() - 1) - margin < se.term->live_bottom_abs();
}

/// The viewport row under window y, through a smooth-scroll glide (the grid is
/// drawn up to a row lower mid-glide). May be -1: the row just above the view.
/// How far below its row the grid is drawn (0..1): a scroll glide between rows
/// plus the glide of a freshly arrived line at the live prompt.
float draw_frac(const Model& m) {
    const Session& se = m.tab();
    const float scroll = m.cfg.smooth_scroll ? se.scroll_d - static_cast<float>(se.scroll_applied) : 0.0f;
    return std::clamp(scroll + se.out_shift, 0.0f, 0.999f);
}

int view_row(const Model& m, float y) {
    const float frac = draw_frac(m);
    const float r = (y - m.metrics.origin_y) / std::max(m.metrics.cell_h, 1.0f) - (frac > 0.001f ? frac : 0.0f);
    const int lo = frac > 0.001f ? -1 : 0;
    return std::clamp(static_cast<int>(std::floor(r)), lo, std::max(m.tab().term ? m.tab().term->rows() - 1 : 0, 0));
}

/// Selecting into the top/bottom margin scrolls; the further out, the faster.
float edge_speed(const Model& m, float y) {
    const float ch = std::max(m.metrics.cell_h, 1.0f);
    const float top = m.metrics.origin_y + ch * 0.5f, bottom = m.size.y - m.metrics.origin_y - ch * 0.5f;
    if (y < top) return 6.0f + (top - y) / ch * 18.0f;
    if (y > bottom) return -(6.0f + (y - bottom) / ch * 18.0f);
    return 0.0f;
}

int cell_of(float v, float origin, float size, int max) {
    return std::clamp(static_cast<int>(std::floor((v - origin) / std::max(size, 1.0f))), 0, std::max(max - 1, 0));
}

FontFamily family_of(const Config& c) {
    return c.fonts.empty() ? FontFamily::mono : kTermRole;
}

mayag::dsl::TermCellMetrics cell_metrics(const Model& m, float size) {
    if (!m.fonts) return mayag::dsl::term_cell_metrics(mayag::layout::default_measurer(), size, m.cfg.line_height, family_of(m.cfg), m.dpi, m.cfg.cell_width);
    const typo::StackMeasurer measurer{*m.fonts};
    return mayag::dsl::term_cell_metrics(measurer, size, m.cfg.line_height, family_of(m.cfg), m.dpi, m.cfg.cell_width);
}

bool theme_page(const Model& m) {
    const auto& ui = m.settings.ui;
    if (!m.settings.open || !ui.query.empty() || ui.filtering || ui.selected < 0) return false;
    const auto specs = setting_specs(m.cfg, m.env.keymap);
    return static_cast<std::size_t>(ui.selected) < specs.size() &&
           specs[static_cast<std::size_t>(ui.selected)].kind == mayag::dsl::SettingSpec::Kind::page;
}

float cell_width(const Model& m, float size) { return cell_metrics(m, size).cell_w; }


/// Bring tab `i` to the front: it is read, and its cursor appears where it is.
void activate(Model& m, std::size_t i) {
    if (i == m.active() || i >= m.tab_count()) return;
    const bool split_before = m.split();
    m.strip.prev = m.tab().sid;   // the tab you came from: ctrl+shift+j brings it in beside you
    m.tabs.select(i);
    m.tab().unread = m.tab().bell = false;
    m.tab().grid_key = 0;
    m.tab().cur_known = false;              // the cursor appears where it is, no flight across tabs
    m.tab().trail.known = false;            // ...nor a trail
    m.tab().fx.ps.clear();
    m.minimap.hover_y = -1.0f;
    wake_blink(m);
    m.tab().cur_a = 1.0f;
    m.settings.open = m.tab().settings;   // the settings have the keyboard exactly while their tab is in front
    m.ssh.manager.open = m.tab().hosts;   // so do the hosts, while theirs is
    if (split_before || m.split()) {   // the focused pane moved: the grid takes its place at once
        m.origin_goal = -1.0f;
        App::fit(m);
    }
    if (lent_free(m, m.tab())) come_home(m);   // you came to it, and no other computer shows it any more
}

std::optional<App::Msg> send(std::string bytes) {
    if (bytes.empty()) return std::nullopt;
    return App::Typed{std::move(bytes)};
}


}  // namespace hand::detail

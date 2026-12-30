// hand::view — the tab strip.
//
// What each tab says is derived from its session (view::tab_info); the strip
// itself is mayag's tab_strip in the configured style.

#include "view.hpp"

#include <mayag/widget/tab_strip.hpp>

#include <cstring>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {

/// The title: your name for it > the running command > the program >
/// the shell's own title > the folder (cfg.tab_title picks one source).
/// `nowhere`: what a tab whose folder is unknown is called.
std::string title_of(const Model& m, const Session& se, const std::string& proc, const std::string& cwd,
                     const std::string& running, const std::string& nowhere = "shell") {
    if (!se.name.empty()) return se.name;
    const bool shell_proc = proc.empty() || is_shell(proc);
    std::string base = cwd.empty() ? std::string{} : cwd.substr(cwd.find_last_of('/') + 1);
    if (base.empty() && !cwd.empty()) base = "/";
    // a shell title that is just the directory ("~/P/hand") says less than the folder
    const bool path_title = se.title.empty() || se.title == "hand" || se.title[0] == '~' || se.title[0] == '/' ||
                            se.title.find(cwd.empty() ? "\x01" : base) != std::string::npos;
    const std::string folder = !base.empty() ? base : nowhere;
    switch (m.cfg.tab_title) {
        case TabTitle::folder:  case TabTitle::folder_program: return folder;
        case TabTitle::program: return !shell_proc ? proc : proc.empty() ? folder : proc;
        case TabTitle::shell:   return se.title.empty() ? folder : se.title;
        case TabTitle::smart:   return !running.empty() ? running : !shell_proc ? proc : !path_title ? se.title : folder;
    }
    return folder;
}

/// folder_program: what runs in the folder, after its name -- the program,
/// by its name alone (`hand · nvim`, not the line it was started with). A
/// shell that runs something of its own (a loop, a function) or a tab whose
/// program this side cannot see: the first word of the command going now.
std::string detail_of(const Model& m, const std::string& proc, const std::string& running) {
    if (m.cfg.tab_title != TabTitle::folder_program) return {};
    if (!proc.empty() && !is_shell(proc)) return proc;
    std::string_view line{running};
    line = line.substr(0, line.find('\n'));
    for (;;) {   // past `A=b` in front of it
        const auto b = line.find_first_not_of(" \t");
        if (b == std::string_view::npos) return {};
        line.remove_prefix(b);
        const std::string_view word = line.substr(0, line.find_first_of(" \t"));
        const auto eq = word.find('=');
        if (eq == std::string_view::npos || eq == 0 || word.find('/') < eq) {
            const auto slash = word.find_last_of('/');
            const std::string_view name = slash == std::string_view::npos || slash + 1 == word.size() ? word : word.substr(slash + 1);
            return is_shell(std::string{name}) ? std::string{} : std::string{name};
        }
        line.remove_prefix(word.size());
    }
}

/// One tab, as the strip shows it.
}  // namespace

namespace {
/// A tab's colour from the colour scheme itself -- its blue, magenta, cyan,
/// green or yellow (red is kept for a production host and failures) --
/// picked by what the tab is about (its machine, else its folder), so the
/// same project is always the same colour and every colour is the theme's.
std::uint32_t scheme_hue(const Model& m, std::string_view key) {
    constexpr int kSlots[] = {4, 5, 6, 2, 3};
    std::uint32_t h = 2166136261u;   // FNV-1a
    for (const char ch : key) h = (h ^ static_cast<unsigned char>(ch)) * 16777619u;
    const std::uint32_t v = m.palette.ansi[static_cast<std::size_t>(kSlots[h % std::size(kSlots)])] & 0xFFFFFFu;
    return v == 0 ? 0x010101u : v;   // 0 means "derive it": pure black is asked for this way
}
}  // namespace

TermTabInfo tab_info(const Model& m, std::size_t i) {
    const Session& se = m.at(i);
    TermTabInfo ti;
    if (se.settings) {   // the settings: ⚙, and where they are kept
        ti.title = "Settings";
        ti.cwd = short_path(m, m.env.config_path);
        ti.process = "settings";
        ti.hue = scheme_hue(m, "settings");
        return ti;
    }
    if (se.tabs_page) {   // the tabs page: how many run
        ti.title = "Tabs";
        std::size_t n = 0;
        m.each_session([&](const Session& s) { n += s.page() ? 0 : 1; });
        for (const auto& [address, rows] : m.ssh.listed)
            for (const kept::Row& k : rows) {
                bool mine = listed_twice(m, k);
                m.each_session([&](const Session& s) { mine = mine || (s.kept_tab == k.id && s.kept_address == address); });
                n += mine ? 0 : 1;
            }
        ti.cwd = std::to_string(n) + " running";
        ti.process = "tabs";
        ti.hue = scheme_hue(m, "tabs");
        return ti;
    }
    if (se.hosts) {   // the hosts page: ⇄, and where the hosts come from
        ti.title = "Hosts";
        ti.cwd = m.ssh.book.config_label.empty() ? "~/.ssh/config" : m.ssh.book.config_label;
        ti.process = "ssh";
        ti.hue = scheme_hue(m, "hosts");
        return ti;
    }
    // an ssh tab: what runs there and where are the far machine's; ssh itself
    // is all this one sees (a typed `ssh` keeps its local shell's folder too)
    const Host* far = se.remote ? &*se.remote : nullptr;
    // a tab kept on another machine: its keeper there says what runs in it and where
    const kept::Row* there = se.place.empty() ? nullptr : kept_row(m, se);
    const std::string proc = there ? there->program : far ? std::string{} : fg_process(se);
    const std::string cwd = far || !se.place.empty() ? remote_cwd(m, se) : cwd_of(m, se);
    // the last command that ran: going now, or how it ended
    std::optional<Term::Command> last;
    if (se.term) {
        const auto& cs = se.term->commands();
        for (auto it = cs.rbegin(); it != cs.rend(); ++it) if (it->ran) { last = *it; break; }
    }
    const std::string running = last && !last->finished ? se.term->command_text(*last) : std::string{};
    ti.title = title_of(m, se, proc, cwd, running, far ? far->alias : std::string{"shell"});
    ti.detail = detail_of(m, proc, running);
    if (ti.detail == ti.title) ti.detail.clear();
    if (!se.place.empty() && ti.title.find(se.place) == std::string::npos) ti.title = se.place + " \u00B7 " + ti.title;   // a tab that runs elsewhere says where
    if (far && se.name.empty() && ti.title != far->alias && ti.title.find(far->alias) == std::string::npos &&
        (far->hostname.empty() || ti.title.find(far->hostname) == std::string::npos))
        ti.title = far->alias + " · " + ti.title;   // ...and so does an ssh tab, whatever names it
    ti.cwd = far || !se.place.empty() ? cwd : short_path(m, cwd);
    ti.process = far ? std::string{"ssh"} : proc;
    if (far) {   // its second line: the machine, or how the link is doing
        ti.host = link_line(m, se);
        ti.host_danger = se.link.dropped || place_down(m, se) != nullptr || (m.cfg.ssh_prod_guard && remote_env(m, *far) == HostEnv::prod);
    }
    if (!far && se.lent) ti.host = lent_free(m, se) ? "the other computer let go" : "open " + shown_where(m, se);   // one of this machine's, in a window elsewhere
    ti.unread = se.unread && i != m.active();
    ti.hue = scheme_hue(m, far ? far->alias : !cwd.empty() ? cwd : ti.title);
    ti.bell = se.bell && i != m.active();
    ti.activity = se.activity;
    if (last) {
        ti.running = !last->finished;
        if (last->finished) {
            ti.last_exit = last->exit_code;
            ti.finished_ago = last->start_ms > 0 ? static_cast<double>(m.wall_ms - last->start_ms - last->duration_ms) / 1000.0 : 99.0;
        } else if (last->start_ms > 0) {
            ti.elapsed = static_cast<double>(m.wall_ms - last->start_ms) / 1000.0;
        }
    }
    // the program's own progress (OSC 9;4): the ring fills, red on error; an
    // indeterminate one turns
    if (se.progress.state != Progress::State::none) {
        ti.running = true;
        if (se.progress.state != Progress::State::indeterminate) {
            ti.progress = se.progress.percent;
            ti.progress_error = se.progress.state == Progress::State::error;
        }
    }
    // an ssh tab connecting, or reconnecting by itself: the ring turns
    if (far && ((se.link.dropped && se.link.retry_at >= 0.0) || (se.link.launched && !se.link.dropped && !se.link.answered) ||
                place_down(m, se) != nullptr))
        ti.running = true;
    return ti;
}

Node tabs(const Ctx& c, const Model& m, float height) {
    std::vector<TermTabInfo> infos;
    infos.reserve(m.tab_count());
    for (std::size_t i = 0; i < m.tab_count(); ++i) infos.push_back(tab_info(m, i));
    const Config& cfg = m.cfg;
    // No clock passed: the strip reads the frame's own (frame_time) and its
    // spinner and ring book their own next frames. It used to take a time
    // argument, and hand once passed m.time -- a model clock that moves only
    // while a frame subscription runs, so the spinner froze whenever nothing
    // else animated. The parameter is gone, so that cannot happen again.
    // Every tab stays on the strip: the floor is 96 px until there are more
    // tabs than that fits, then they share what there is -- down to a couple
    // of letters -- instead of the last ones (the active one, even) being
    // clipped off the end. Told the strip's width, each tab picks what to
    // say for the room it gets (the strip's responsive tiers).
    const float reserve = (cfg.tab_new_button ? 40.0f : 0.0f) + (!cfg.decorations ? 3.0f * std::round(height * 1.55f) : 0.0f) + 16.0f;
    const float fit = (m.win.x - reserve) / static_cast<float>(std::max<std::size_t>(m.tab_count(), 1)) - 4.0f;
    const float floor = std::clamp(fit, 34.0f, std::min(96.0f, cfg.tab_width));
    // a translucent window: the strip is the same glass, a little denser
    // (its paper lies over the window's: alpha 0.35 over 0.8 reads ~0.87)
    const float paper_alpha = std::clamp(1.0f - (1.0f - cfg.opacity) * 4.5f, 0.35f, 1.0f);
    return tab_strip(c, "tabs", infos, static_cast<int>(m.active()), &m.strip.motion,
                     {.show_numbers = m.strip.show_numbers || (m.arrange.open && !m.tab().page()),
                      .max_tab = cfg.tab_width, .min_tab = floor,
                      .height = height, .width = m.win.x,
                      .style = cfg.tab_style,
                      .radius = cfg.tab_radius >= 0.0f ? cfg.tab_radius : 3.0f * cfg.roundness,
                      .icon = cfg.tab_icon, .subtitle = cfg.tab_subtitle && height >= 36.0f,
                      .activity = cfg.tab_activity, .hue = cfg.tab_colors, .new_button = cfg.tab_new_button, .new_menu = cfg.tab_new_button && !m.ssh.book.hosts.empty(),
                      .close = cfg.tab_close, .motion = cfg.tab_anim,
                      .number_prefix = m.arrange.open ? "" : m.env.keymap == mayag::Keymap::mac ? "\u2318" : "alt+",   // ⌘1..9 / alt+1..9: the key that works (arrange: the digit alone)
                      .bottom = cfg.tab_bottom, .window_controls = !cfg.decorations, .paper_alpha = paper_alpha});
}

}  // namespace hand::view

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
std::string title_of(const Model& m, const Session& se, const std::string& proc, const std::string& cwd,
                     const std::string& running) {
    if (!se.name.empty()) return se.name;
    const bool shell_proc = proc.empty() || is_shell(proc);
    std::string base = cwd.empty() ? std::string{} : cwd.substr(cwd.find_last_of('/') + 1);
    if (base.empty() && !cwd.empty()) base = "/";
    // a shell title that is just the directory ("~/P/hand") says less than the folder
    const bool path_title = se.title.empty() || se.title == "hand" || se.title[0] == '~' || se.title[0] == '/' ||
                            se.title.find(cwd.empty() ? "\x01" : base) != std::string::npos;
    const std::string folder = !base.empty() ? base : "shell";
    switch (m.cfg.tab_title) {
        case TabTitle::folder:  return folder;
        case TabTitle::program: return !shell_proc ? proc : proc.empty() ? folder : proc;
        case TabTitle::shell:   return se.title.empty() ? folder : se.title;
        case TabTitle::smart:   return !running.empty() ? running : !shell_proc ? proc : !path_title ? se.title : folder;
    }
    return folder;
}

/// One tab, as the strip shows it.
TermTabInfo tab_info(const Model& m, std::size_t i) {
    const Session& se = m.at(i);
    TermTabInfo ti;
    if (se.settings) {   // the settings: ⚙, and where they are kept
        ti.title = "Settings";
        ti.cwd = short_path(m, m.env.config_path);
        ti.process = "settings";
        return ti;
    }
    if (se.hosts) {   // the host manager: ⇄, and where the hosts come from
        ti.title = "Hosts";
        ti.cwd = m.ssh.book.config_label.empty() ? "~/.ssh/config" : m.ssh.book.config_label;
        ti.process = "ssh";
        return ti;
    }
    if (se.review) {   // an agent's changes: whose, and how many
        const auto t = m.tabs.find(se.review_of);
        const auto* a = t ? &m.at(*t).agent : nullptr;
        ti.title = "Review" + (a && !a->files.empty() ? "  \u00B1" + std::to_string(a->files.size()) : std::string{});
        ti.cwd = a ? a->root : std::string{};
        ti.process = "edit";
        return ti;
    }
    if (se.file) {   // a file: its name, where it lives, ✎ for an editor, ● while unsaved
        const std::string& p = se.file->path;
        const auto slash = p.find_last_of("/\\");
        ti.title = se.name.empty() ? p.substr(slash == std::string::npos ? 0 : slash + 1) : se.name;
        ti.cwd = se.file->host ? (slash == std::string::npos ? std::string{} : p.substr(0, slash))
                               : short_path(m, slash == std::string::npos ? std::string{} : p.substr(0, slash));
        ti.process = "edit";
        if (const auto& h = se.file->host) {   // on another machine: the tab says which, like its ssh tab
            ti.host = (h->user.empty() ? "" : h->user + "@") + (h->hostname.empty() ? h->alias : h->hostname);
            ti.host_danger = m.cfg.ssh_prod_guard && remote_env(m, *h) == HostEnv::prod;
        }
        ti.dirty = !se.file->loading && se.file->st.ed.dirty();
        ti.running = se.file->saving.has_value();
        return ti;
    }
    const std::string proc = fg_process(se);
    const std::string cwd = se.term ? se.term->cwd() : std::string{};
    // the last command that ran: going now, or how it ended
    std::optional<Term::Command> last;
    if (se.term) {
        const auto& cs = se.term->commands();
        for (auto it = cs.rbegin(); it != cs.rend(); ++it) if (it->ran) { last = *it; break; }
    }
    const std::string running = last && !last->finished ? se.term->command_text(*last) : std::string{};
    ti.title = title_of(m, se, proc, cwd, running);
    ti.cwd = short_path(m, cwd);
    ti.process = proc;
    if (const auto& r = remote_of(se)) {   // a remote tab: named for the machine, its second line the address
        if (se.name.empty() && m.cfg.tab_title != TabTitle::shell) ti.title = r->alias;
        const bool retrying = se.link.dropped && se.link.retry_at >= 0.0;
        const bool connecting = se.link.launched && !se.link.dropped && !se.link.answered;
        ti.host = retrying ? "reconnecting" : se.link.dropped ? "disconnected" : connecting ? "connecting\u2026"
                : (r->user.empty() ? "" : r->user + "@") + r->hostname;
        if (!retrying && !se.link.dropped && !connecting)   // its round trip, as last measured (a slow link says so)
            if (const auto l = m.ssh.manager.links.find(r->alias); l != m.ssh.manager.links.end() && l->second.state == SshHost::Link::up && l->second.rtt_ms >= 0)
                ti.host += " \u00B7 " + std::to_string(l->second.rtt_ms) + " ms";
        ti.host_danger = se.link.dropped || (m.cfg.ssh_prod_guard && remote_env(m, *r) == HostEnv::prod);
        if (se.link.launched) ti.process = "ssh";
    }
    // an agent at work here: how many files it changed since it started
    if (!se.agent.base.empty() && !se.agent.files.empty()) ti.title += "  \u00B1" + std::to_string(se.agent.files.size());
    ti.unread = se.unread && i != m.active();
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
    if (const auto& r = remote_of(se); r && se.link.dropped && se.link.retry_at >= 0.0) ti.running = true;   // reconnecting: the ring turns
    if (const auto& r = remote_of(se); r && se.link.launched && !se.link.dropped && !se.link.answered) ti.running = true;   // connecting: so does it
    return ti;
}

}  // namespace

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
    // tabs than that fits (the column is narrower beside the file pane), then
    // they share what there is -- down to an icon's width -- instead of the
    // last ones (the active one, even) being clipped off the end.
    const float reserve = (cfg.tab_new_button ? 40.0f : 0.0f) + (!cfg.decorations && !pane_holds_corner(m) ? 3.0f * std::round(height * 1.55f) : 0.0f) + 16.0f;
    const float fit = (m.size.x - reserve) / static_cast<float>(std::max<std::size_t>(m.tab_count(), 1)) - 4.0f;
    const float floor = std::clamp(fit, 34.0f, std::min(96.0f, cfg.tab_width));
    return tab_strip(c, "tabs", infos, static_cast<int>(m.active()), &m.strip.motion,
                     {.show_numbers = m.strip.show_numbers,
                      .max_tab = cfg.tab_width, .min_tab = floor,
                      .height = height,
                      .style = cfg.tab_style,
                      .radius = cfg.tab_radius >= 0.0f ? cfg.tab_radius : 3.0f * cfg.roundness,
                      .icon = cfg.tab_icon, .subtitle = cfg.tab_subtitle && height >= 36.0f,
                      .activity = cfg.tab_activity, .hue = cfg.tab_colors, .new_button = cfg.tab_new_button,
                      .close = cfg.tab_close, .motion = cfg.tab_anim,
                      .number_prefix = m.env.keymap == mayag::Keymap::mac ? "\u2318" : "alt+",   // ⌘1..9 / alt+1..9: the key that works
                      .bottom = cfg.tab_bottom, .window_controls = !cfg.decorations && !pane_holds_corner(m)});
}

}  // namespace hand::view

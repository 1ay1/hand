// hand::App — the file pane beside the terminal (ctrl+shift+e).
//
// It shows the active tab's directory: the local shell's (OSC 7: hand's
// fish / zsh / bash / PowerShell integration reports every cd), or, for an
// ssh tab, the remote machine's over SFTP (the remote shell's OSC 7 if it
// sends one, else the login directory). It follows the shell until you
// browse elsewhere; "follow" brings it back. Listings run as tasks: a
// network share or a slow link never stalls a frame.

#include "detail.hpp"
#include "fx/fx.hpp"

#include <hand/core/shellword.hpp>
#include <hand/ssh/remote.hpp>


#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {

std::string lower(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

/// Is `host` (from OSC 7) this machine?
bool is_here(const Model& m, const std::string& host) {
    if (host.empty() || host == "localhost") return true;
    const std::string me = lower(m.env.host_name);
    const std::string h = lower(host);
    return h == me || h.rfind(me + ".", 0) == 0;
}

struct Place {
    std::string where;              ///< "" local, else an alias
    std::optional<Host> host;
    std::string dir;                ///< the shell's directory ("" = unknown: login dir / start dir)
    std::string note;
};

/// The terminal the file panel follows: the one the tab in front takes its
/// place from (null: a page, or a file whose shell is gone).
const Session* pane_anchor(const Model& m) { return terminal_of(m, m.tab()); }

/// Where the terminal the panel follows is: its shell's folder, on its
/// machine. (An editor tab never moves the panel; its terminal does.)
Place place_of(const Model& m) {
    Place p;
    const Session* anchor = pane_anchor(m);
    if (!anchor) {   // no terminal behind this tab (a file opened from the panel, its shell gone): where hand started
        p.dir = m.env.cwd;
        return p;
    }
    const Session& se = *anchor;
    const auto& r = remote_of(se);
    const std::string osc_host = se.term ? se.term->cwd_host() : std::string{};
    const std::string osc_dir = se.term ? se.term->cwd() : std::string{};
    if (r && !se.link.dropped) {
        p.where = r->alias;
        p.host = m.ssh.book.find(r->alias) ? *m.ssh.book.find(r->alias) : *r;
        // a remote shell's OSC 7 names its own host; a stale local one does not count
        if (!osc_dir.empty() && !is_here(m, osc_host)) p.dir = osc_dir;
        else p.note = "The remote shell does not report its directory: showing where you log in. Add OSC 7 to its prompt to follow cd.";
        return p;
    }
    if (!osc_dir.empty() && is_here(m, osc_host)) p.dir = osc_dir;
    else {
        p.dir = m.env.cwd;
        p.note = "This shell does not report its directory (fish, zsh, bash and PowerShell do with shell integration): showing where it started.";
    }
    return p;
}


/// What the tab's shell speaks: the remote login shell is POSIX; here it is
/// the configured (or default) shell's dialect -- whatever OS this is.
Dialect tab_dialect(const Model& m) {
    return m.pane.where.empty() ? shell_dialect(m.cfg.shell.empty() ? m.env.shell : m.cfg.shell) : Dialect::posix;
}

/// The path as one shell word, for the shell that will read it.
std::string shell_quote(const Model& m, const std::string& path) { return quote_word(tab_dialect(m), path); }

std::string cd_command(const Model& m, const std::string& path) { return cd_line(tab_dialect(m), path); }

}  // namespace

namespace detail {

FilePaneProps pane_props(const Model& m) {
    FilePaneProps p;
    p.path = m.pane.path;
    p.where = m.pane.where;
    p.where_danger = m.pane.host && m.cfg.ssh_prod_guard && remote_env(m, *m.pane.host) == HostEnv::prod;
    p.entries = m.pane.entries;
    for (auto& e : p.entries)   // the glow fades over ~2.5 s
        if (const auto it = m.pane.fresh_at.find(e.name); it != m.pane.fresh_at.end())
            e.fresh = std::clamp(1.0f - static_cast<float>((m.time - it->second) / 2.5), 0.0f, 1.0f);
    p.loading = m.pane.loading;
    p.shell_dir = m.pane.followed;   // its row is marked >_
    p.tree = m.cfg.files_tree;
    p.following = m.pane.following;
    p.compact = m.cfg.files_compact;
    p.error = m.pane.error;
    if (m.pane.awaiting_login && m.pane.host) {
        // where the login happens: a terminal on this host, if one is open
        int on = -1;
        for (std::size_t i = 0; i < m.tab_count(); ++i)
            if (const auto& r = remote_of(m.at(i)); r && r->alias == m.pane.host->alias && m.at(i).pty) { on = static_cast<int>(i); break; }
        p.waiting = on >= 0 ? "Type the password in tab " + std::to_string(on + 1) + " \u2014 the files appear here as soon as it is in. One login serves both."
                            : "This host wants a password. ssh to it in a terminal here; the files appear as soon as it is in.";
    }
    p.busy = m.pane.busy;
    p.note = m.pane.note;
    p.width = m.pane.width;
    p.left = m.cfg.files_left;
    p.now = unix_now(m);
    p.dirs_first = m.cfg.files_dirs_first;
    p.git = m.cfg.files_git;
    p.size_bars = m.cfg.files_size_bars;
    p.age = m.cfg.files_age;
    p.type_colors = m.cfg.files_type_colors;
    p.preview_lines = static_cast<int>(m.cfg.files_preview_lines);
    // the list is terminal text -- the terminal's face and size, zoom included;
    // the pane's header and toolbar are interface text
    // names: the setting, else by density -- compact sets them in the interface's size (Zed's), comfortable in the terminal's
    const float zoom = m.font_size / std::max(m.cfg.font_size, 1.0f);   // ctrl+= / ctrl+- scale the panel's names too
    p.text_size = m.cfg.files_font_size > 0.0f ? m.cfg.files_font_size * zoom : m.cfg.files_compact ? m.ui_font_size * zoom : m.font_size;
    p.family = family_of(m.cfg);
    p.children = m.pane.children;
    if (m.pane.clip_where == m.pane.where) { p.clip = m.pane.clip; p.clip_cut = m.pane.clip_cut; }
    else p.clip = m.pane.clip;   // from the other machine: a paste carries it over (never dimmed here)
    p.undo = m.pane.undo && m.pane.undo_where == m.pane.where ? m.pane.undo_label : std::string{};
    p.can_back = !m.pane.back.empty();
    p.can_forward = !m.pane.forward.empty();
    // the title band sits level with the tab strip and wears its paper: one
    // line of chrome across the window (the strip's full height even while it
    // is hidden, so the band never jumps when a second tab opens)
    p.title_h = std::clamp(m.cfg.tab_height, 22.0f, 60.0f);
    p.window_controls = pane_holds_corner(m);
    p.views = side_views();
    p.view = 0;
    // the editor tabs on this pane's machine: their rows say so
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        const auto& f = m.at(i).file;
        if (!f || (f->host ? f->host->alias : std::string{}) != m.pane.where) continue;
        p.open_files.push_back(f->path);
        if (!f->loading && f->st.ed.dirty()) p.dirty_files.push_back(f->path);
        if (i == m.active()) p.active_file = f->path;
    }
    // the preview is for browsing: while the pane has the keyboard (with an
    // editor or a shell in use it was a stale peek at something else)
    if (m.cfg.files_preview && m.pane.ui.focused && m.pane.preview && !m.pane.preview_path.empty()) p.preview = m.pane.preview;
    std::string shown = m.pane.path;
    if (m.pane.where.empty()) {   // ~ for home, as the shell writes it
        std::string home = m.env.home;
        for (char& ch : home) if (ch == '\\') ch = '/';
        while (home.size() > 1 && home.back() == '/') home.pop_back();
        p.home = home;
        if (!home.empty() && lower(shown).rfind(lower(home), 0) == 0 && (shown.size() == home.size() || shown[home.size()] == '/'))
            shown = "~" + shown.substr(home.size());
        p.title = shown;
    } else {
        p.title = m.pane.where + ":" + shown;
    }
    return p;
}

bool pane_glowing(const Model& m) {
    for (const auto& [name, at] : m.pane.fresh_at)
        if (m.time - at < 2.5) return true;
    return false;
}

}  // namespace detail

/// List `dir` where the pane looks (a task), and show it. `quiet`: a watch
/// re-read of the same folder (no spinner; what changed glows).
///
/// Leaving a folder remembers where you were in it (its selected name and
/// scroll) and arriving at one puts you back there -- or, going up, on the
/// folder you came out of (ranger, yazi, Finder). `remember`: the move is
/// one the back/forward history should hold.
enum class Hist : std::uint8_t { record, keep };
static std::string selected_name(const Model& m) {
    const auto props = detail::pane_props(m);
    const auto rows = file_pane_rows(props, m.pane.ui);
    const int s = m.pane.ui.sel;
    if (s < 0 || s >= static_cast<int>(rows.size()) || !rows[static_cast<std::size_t>(s)].e) return {};
    const auto& r = rows[static_cast<std::size_t>(s)];
    return r.depth == 0 ? r.e->name : std::string{file_pane_detail::leaf_of(r.dir)};   // a tree row: its top folder
}
static App::Cmd pane_list(Model& m, std::string dir, bool quiet = false, Hist hist = Hist::record) {
    if (!quiet && dir != m.pane.path && !m.pane.path.empty()) {
        m.pane.spots[m.pane.path] = {selected_name(m), m.pane.ui.scroll.offset.y};
        if (hist == Hist::record) {
            m.pane.back.push_back(m.pane.path);
            if (m.pane.back.size() > 100) m.pane.back.erase(m.pane.back.begin());
            m.pane.forward.clear();
        }
        // where to land: the remembered spot, or the child you came up out of
        const std::string up_from = m.pane.path.size() > dir.size() && m.pane.path.rfind(dir, 0) == 0
                                        ? m.pane.path.substr(dir.size() + (dir.back() == '/' ? 0 : 1)) : std::string{};
        const auto sp = m.pane.spots.find(dir);
        m.pane.land_on = !up_from.empty() ? up_from.substr(0, up_from.find('/')) : sp != m.pane.spots.end() ? sp->second.name : std::string{};
        m.pane.ui.scroll.offset.y = up_from.empty() && sp != m.pane.spots.end() ? sp->second.scroll : 0.0f;
        m.pane.ui.sel = 0;
        m.pane.ui.marked.clear();
        m.pane.ui.anchor = -1;
        m.pane.ui.expanded.clear();
        m.pane.ui.naming.reset();
        m.pane.ui.menu.reset();
    } else if (!quiet && dir == m.pane.path) {
        m.pane.land_on = selected_name(m);   // a refresh keeps you where you are
    }
    // A remote folder seen this run: show it now and re-list quietly -- what
    // changed since glows a round trip later, instead of a spinner for one.
    if (!quiet && !m.pane.where.empty() && m.pane.host && !dir.empty())
        if (const auto* c = m.remote_dirs.find(m.pane.host->alias + '\x1f' + dir)) {
            if (dir != m.pane.path) { m.pane.fresh_at.clear(); m.pane.ui.filter.clear(); m.pane.ui.filtering = false; }
            m.pane.path = dir;
            m.pane.entries = *c->entries;
            m.pane.loading = false;
            m.pane.error.clear();
            m.pane.preview_path.clear();
            quiet = true;
        }
    if (!quiet) {
        if (dir != m.pane.path) { m.pane.fresh_at.clear(); m.pane.ui.filter.clear(); m.pane.ui.filtering = false; }
        m.pane.path = dir;
        m.pane.loading = true;
        m.pane.error.clear();
        m.pane.awaiting_login = false;
    }
    const std::uint64_t token = ++m.pane.token;
    if (m.pane.where.empty())   // read-only, so even demo shots list for real
        return App::Cmd::task(fx::list_local, token, std::move(dir), m.cfg.files_git, quiet);
    if (!m.pane.host || m.cfg.demo) return {};
    return App::Cmd::task(fx::list_remote_pane, token, *m.pane.host, m.ssh.book, std::move(dir), quiet, m.cfg.files_git);
}

/// The selection's preview: read it (a task) when the selection moved.
static App::Cmd pane_preview(Model& m) {
    const bool remote = !m.pane.where.empty();
    if (!m.pane.open || !m.cfg.files_preview || (remote && (!m.pane.host || m.cfg.demo))) {
        m.pane.preview.reset(); m.pane.preview_path.clear();
        return {};
    }
    // the row selected -- a tree row inside an opened folder too (indexing the
    // top level by the row number previewed the wrong file once a folder opened)
    const auto props = detail::pane_props(m);
    const auto rows = file_pane_rows(props, m.pane.ui);
    const int s = m.pane.ui.sel;
    if (rows.empty() || !m.pane.ui.focused || s < 0 || s >= static_cast<int>(rows.size()) || !rows[static_cast<std::size_t>(s)].e) {
        m.pane.preview.reset(); m.pane.preview_path.clear(); return {};
    }
    const std::string path = file_row_path(rows[static_cast<std::size_t>(s)], props.sep);
    if (path == m.pane.preview_path) return {};
    m.pane.preview_path = path;
    // remote: over the shared connection; one in flight (a newer selection replaces it)
    if (remote) return App::Cmd::task(TaskKey{"pane.preview"}, fx::preview_remote, *m.pane.host, m.ssh.book, path,
                                      static_cast<int>(m.cfg.files_preview_lines));
    return App::Cmd::task(fx::preview_local, path, static_cast<int>(m.cfg.files_preview_lines));
}

App::Cmd App::update(Model& m, PanePreview p) {
    if (p.path != m.pane.preview_path) return {};
    m.pane.preview = std::move(p.preview);
    if (!m.pane.preview) m.pane.preview_path.clear();
    return {};
}

App::Cmd App::update(Model& m, PaneWatch) {
    if (m.pane.awaiting_login) return {};   // PaneLogin watches the socket meanwhile
    if (!m.pane.open || m.pane.loading || m.pane.path.empty() || !m.cfg.files_watch) return {};
    return pane_list(m, m.pane.path, true);
}

/// While waiting on a login: ask the socket (a task); when it's up, list.
App::Cmd App::update(Model& m, PaneLogin l) {
    if (!m.pane.awaiting_login || !m.pane.host || m.pane.host->alias != (l.alias.empty() ? m.pane.host->alias : l.alias)) return {};
    if (!l.answer) return Cmd::task(fx::login_check, *m.pane.host, m.ssh.book);
    if (!l.up) return {};
    m.pane.awaiting_login = false;
    return pane_list(m, m.pane.path, false);   // the login landed: the folder, now
}

/// The panel follows another terminal now: keep what it showed for the old
/// one, bring back what it showed for this one (shown at once; pane_sync then
/// re-reads it quietly, or follows the shell if it moved).
static App::Cmd pane_refresh_tree(Model& m);
static bool swap_tab_view(Model& m, std::uint64_t now) {
    if (now == m.pane.shown_for) return false;
    auto& pn = m.pane;
    pn.awaiting_login = false;   // the re-list after the swap decides again
    if (pn.shown_for != 0 && !pn.path.empty())
        pn.by_tab[pn.shown_for] = {pn.where, pn.host, pn.path, pn.followed, pn.entries, pn.children,
                                   pn.ui.sel, pn.ui.scroll.offset.y, pn.ui.expanded, pn.ui.marked, pn.ui.filter,
                                   pn.back, pn.forward, pn.spots};
    pn.shown_for = now;
    pn.ui.naming.reset(); pn.ui.menu.reset(); pn.ui.drag.reset(); pn.ui.filtering = false; pn.ui.anchor = -1;
    pn.preview_path.clear();
    const auto it = pn.by_tab.find(now);
    if (it == pn.by_tab.end()) {   // a terminal the pane never showed: a fresh start where its shell is
        pn.back.clear(); pn.forward.clear(); pn.spots.clear();
        pn.ui.expanded.clear(); pn.ui.marked.clear(); pn.ui.filter.clear();
        pn.children = std::make_shared<std::map<std::string, std::vector<FileEntry>>>();
        pn.path.clear(); pn.followed.clear(); pn.reveal.clear(); pn.workspace.clear(); pn.following = true;
        pn.entries.clear();
        return false;
    }
    auto v = std::move(it->second);
    pn.by_tab.erase(it);
    pn.where = v.where; pn.host = v.host; pn.path = v.path; pn.followed = v.followed;
    pn.workspace = v.path;   // the tree it showed is the workspace it comes back to
    pn.following = v.path == v.followed;
    pn.reveal.clear();
    pn.entries = std::move(v.entries);
    pn.children = v.children ? v.children : std::make_shared<std::map<std::string, std::vector<FileEntry>>>();
    pn.ui.sel = v.sel; pn.ui.scroll.offset.y = v.scroll;
    pn.ui.expanded = std::move(v.expanded); pn.ui.marked = std::move(v.marked); pn.ui.filter = std::move(v.filter);
    pn.back = std::move(v.back); pn.forward = std::move(v.forward); pn.spots = std::move(v.spots);
    pn.loading = false; pn.error.clear(); pn.fresh_at.clear();
    return true;
}

/// The file panel is the TERMINAL's workspace, as a tree. hand is a terminal
/// first: the tree is rooted where its shell began, and a cd never re-roots it
/// -- the shell's folder is revealed in place (opened down to, marked >_,
/// selected), a cd above the top grows the tree upward (what was open stays
/// open), and only a cd somewhere unrelated starts a new workspace there. An
/// editor tab is that shell's work: in front of it the tree stays its
/// terminal's (the file's row is marked open). Each terminal keeps its own.
static App::Cmd pane_children(Model& m, const std::string& dir);
static bool select_path(Model& m, const std::string& want);
namespace {
/// `d` inside `root` (strictly)?
bool inside(const std::string& root, const std::string& d) {
    if (root.empty() || d.size() <= root.size() || d.compare(0, root.size(), root) != 0) return false;
    const char last = root.back(), next = d[root.size()];
    return last == '/' || last == '\\' || next == '/' || next == '\\';
}
/// Open every folder from the tree's top down to `d` (inclusive), listing the
/// ones whose contents the tree doesn't have yet.
void open_down_to(Model& m, const std::string& d, std::vector<App::Cmd>& cmds) {
    std::vector<std::string> chain;
    for (std::string q = d; inside(m.pane.path, q); q = file_pane_detail::parent(q)) chain.push_back(q);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
        if (m.pane.ui.expanded.insert(*it).second || !m.pane.children->count(*it)) cmds.push_back(pane_children(m, *it));
}
}  // namespace

/// Show the shell's folder `d` in the tree (see pane_sync).
static App::Cmd reveal_shell(Model& m, const std::string& d) {
    if (d.empty()) {   // the shell doesn't say (a remote without OSC 7): where you log in, once
        if (!m.pane.path.empty()) return {};
        m.pane.followed.clear();
        return pane_list(m, d);   // PaneListed records the resolved login folder as the shell's
    }
    m.pane.followed = d;
    if (!m.cfg.files_tree) {   // files.view list: one folder at a time, the shell's
        if (!m.pane.following && !m.pane.path.empty()) return {};   // browsing elsewhere: a cd doesn't yank you back (f / the chip does)
        m.pane.reveal.clear();
        if (m.pane.workspace.empty() || (d != m.pane.workspace && !inside(m.pane.workspace, d))) m.pane.workspace = d;
        return d == m.pane.path ? App::Cmd{} : pane_list(m, d);
    }
    if (m.pane.path.empty() || (d != m.pane.path && !inside(m.pane.path, d) && !inside(d, m.pane.path))) {
        m.pane.workspace = d;
        m.pane.following = true;
        return pane_list(m, d);   // the first look, or a new workspace
    }
    // browsing the tree elsewhere: the >_ mark moves with the shell, the tree stays where you put it
    if (!m.pane.following) return {};
    m.pane.reveal.clear();
    if (d == m.pane.path) return {};   // back at the top: its rows are the list itself
    std::vector<App::Cmd> cmds;
    if (inside(d, m.pane.path)) {   // above the top: the tree grows upward, what was open stays open
        const std::string old_top = m.pane.path;
        m.pane.workspace = d;
        auto keep = m.pane.ui.expanded;
        cmds.push_back(pane_list(m, d, false, Hist::keep));
        m.pane.ui.expanded = std::move(keep);
        open_down_to(m, old_top, cmds);
        m.pane.reveal.clear();   // the shell is at the top: nothing to select below it
        return App::Cmd::batch(std::move(cmds));
    }
    open_down_to(m, d, cmds);   // inside: open down to it, and land on it
    m.pane.reveal = d;
    if (select_path(m, d)) m.pane.reveal.clear();
    return App::Cmd::batch(std::move(cmds));
}

App::Cmd App::pane_sync(Model& m) {
    if (!m.pane.open || m.pane.view != PaneModel::View::files) return {};   // the hosts view: files catch up when shown
    const Session* anchor = pane_anchor(m);
    if (!anchor) return {};   // a page, or a file whose shell is gone: the panel keeps what it showed
    const bool restored = swap_tab_view(m, anchor->sid.get());
    const Place p = place_of(m);
    const bool moved_machine = p.where != m.pane.where;
    if (moved_machine) {   // a new machine: a new tree, at its shell's directory
        m.pane.where = p.where;
        m.pane.host = p.host;
        m.pane.awaiting_login = false;
        m.pane.path.clear();
        m.pane.workspace.clear();
        m.pane.following = true;
        m.pane.entries.clear();
        m.pane.ui.expanded.clear();
        m.pane.ui.sel = 0;
        m.pane.ui.scroll.offset.y = 0.0f;
    }
    m.pane.note = p.note;
    if (!moved_machine && (p.dir == m.pane.followed || (p.dir.empty() && !m.pane.path.empty()))) {
        // back on a terminal: what it showed is on screen already; look again, quietly
        if (restored) return Cmd::batch(pane_list(m, m.pane.path, true), pane_refresh_tree(m), pane_preview(m));
        return {};
    }
    return reveal_shell(m, p.dir);
}

App::Cmd App::update(Model& m, TogglePane) { return show_side(m, 0, true); }

/// The sidebar: Files or Hosts in one panel (one width, one side). Opening
/// it, or switching what it shows, gives it the keyboard; asking again for
/// the view it already shows, while it has the keyboard, hides it.
App::Cmd App::show_side(Model& m, int view, bool toggle) {
    using V = PaneModel::View;
    const V want = view == 1 ? V::hosts : V::files;
    const auto focus = [&](bool on) { m.pane.ui.focused = on; m.pane.hosts.focused = on; };
    if (toggle && m.pane.open && m.pane.ui.focused && m.pane.view == want) {   // open and in use: hide it
        m.pane.open = false;
        focus(false);
        fit(m);
        return {};
    }
    const bool was_open = m.pane.open;
    m.pane.view = want;
    focus(true);
    m.pane.hosts.menu.reset();
    m.pane.ui.menu.reset();
    if (!was_open) {
        m.pane.open = true;
        m.pane.width = m.cfg.files_width;
        m.pane.ui.show_hidden = m.cfg.files_hidden;
        m.pane.ui.sort = static_cast<FileSort>(std::clamp(m.cfg.files_sort, 0, 3));
        m.pane.where = "\x01";   // force a fresh look at where the shell is
        fit(m);
    }
    if (want == V::hosts) return hosts_shown(m);
    return Cmd::batch(pane_sync(m), pane_preview(m));
}

App::Cmd App::update(Model& m, PaneResize r) {
    // By position: the width at the press plus the pointer's travel since,
    // so the edge stays under the pointer (fit() clamps; summing deltas would
    // carry the clamped-away pixels and drift).
    // `dragging` is exactly "the grip is held": set by the press, cleared by
    // the release, by nothing else. (A pause timer used to clear it, so a
    // pause mid-drag re-wrapped a 10k-line history -- 863k cells, ~14 ms --
    // under a pointer still held, and the next move dropped the frame.)
    if (r.begin) { m.pane.grab_width = m.pane.width; m.pane.dragging = true; return {}; }
    if (r.end) { m.pane.dragging = false; fit(m); return {}; }   // released: every grid fits now
    m.pane.width = m.pane.grab_width + r.grow;
    fit(m);   // the layout follows the pointer; grids within the frame budget too (see fit)
    m.cfg.files_width = m.pane.width;   // remembered (saved with the settings)
    return {};
}

/// Put the selection on the row whose path (or, top level, name) is `want`;
/// false when it is not shown.
static bool select_path(Model& m, const std::string& want) {
    if (want.empty()) return false;
    const auto p = detail::pane_props(m);
    const auto rows = file_pane_rows(p, m.pane.ui);
    for (std::size_t q = 0; q < rows.size(); ++q) {
        if (!rows[q].e) continue;
        if (file_row_path(rows[q], p.sep) == want || (rows[q].depth == 0 && rows[q].e->name == want)) {
            m.pane.ui.sel = static_cast<int>(q);
            file_pane_detail::reveal_row(m.pane.ui, static_cast<int>(q), file_pane_detail::row_h(file_pane_detail::name_px(p), p.compact));
            return true;
        }
    }
    return false;
}
/// The path of the row selected ("" none).
static std::string selected_path(const Model& m) {
    const auto p = detail::pane_props(m);
    const auto rows = file_pane_rows(p, m.pane.ui);
    const int s = m.pane.ui.sel;
    if (s < 0 || s >= static_cast<int>(rows.size()) || !rows[static_cast<std::size_t>(s)].e) return {};
    return file_row_path(rows[static_cast<std::size_t>(s)], p.sep);
}
/// Re-list the open tree folders (a change may have touched them).
static App::Cmd pane_children(Model& m, const std::string& dir) {
    if (m.pane.where.empty()) return App::Cmd::task(fx::list_children_local, dir, m.cfg.files_git);
    if (!m.pane.host || m.cfg.demo) return {};
    return App::Cmd::task(fx::list_children_remote, *m.pane.host, m.ssh.book, dir, m.cfg.files_git);
}
static App::Cmd pane_refresh_tree(Model& m) {
    std::vector<App::Cmd> cmds;
    for (const auto& d : m.pane.ui.expanded) cmds.push_back(pane_children(m, d));
    return App::Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, PaneChildren c) {
    if (!m.pane.ui.expanded.count(c.path)) return {};   // closed again meanwhile
    if (!c.error.empty()) {   // a folder it can't read: closed, and why
        m.pane.ui.expanded.erase(c.path);
        m.toast.card = Toast{.title = "Can't open " + std::string{file_pane_detail::leaf_of(c.path)}, .body = c.error, .kind = Toast::Kind::warning};
        ++m.toast.serial;
        return {};
    }
    const std::string keep = selected_path(m);
    auto next = std::make_shared<std::map<std::string, std::vector<FileEntry>>>(*m.pane.children);
    (*next)[c.path] = std::move(c.entries);
    m.pane.children = std::move(next);
    // a cd revealed a folder: land on it once the rows down to it are in
    if (!m.pane.reveal.empty() && select_path(m, m.pane.reveal)) m.pane.reveal.clear();
    else (void)select_path(m, keep);   // rows came in above it: stay on the same file
    return pane_preview(m);       // (a no-op while the selected path is the one previewed)
}

App::Cmd App::update(Model& m, PaneListed r) {
    if (r.token != m.pane.token) return {};   // an older request
    if (!m.pane.where.empty() && m.pane.host && r.error.empty() && !r.path.empty())
        m.remote_dirs.put(m.pane.host->alias + '\x1f' + r.path, r.entries);   // what returning here shows at once
    if (r.notice == Notice::quiet && !m.pane.error.empty() && r.error.empty() && r.path == m.pane.path)
        r.notice = Notice::loud;   // it works now (the login came up in the terminal): show it, no Try again needed
    if (r.notice == Notice::quiet) {   // a watch re-read: same folder, glow what changed
        if (!m.pane.where.empty() && m.pane.host && remote::needs_password(r.error) && !m.cfg.demo && r.path == m.pane.path && m.pane.entries.empty())
            m.pane.awaiting_login = true;   // nothing shown yet, and it needs the terminal's login: wait for it
        if (!r.error.empty() || r.path != m.pane.path) return {};
        std::map<std::string, const FileEntry*> before;
        for (const auto& e : m.pane.entries) before[e.name] = &e;
        bool changed = r.entries.size() != m.pane.entries.size();
        for (const auto& e : r.entries) {
            const auto it = before.find(e.name);
            const bool fresh = it == before.end() || it->second->size != e.size || it->second->mtime != e.mtime;
            if (fresh) m.pane.fresh_at[e.name] = m.time;
            changed = changed || fresh || it->second->git != e.git;
        }
        if (!changed && m.pane.land_on.empty()) return {};
        // keep the selection on the same file as rows come and go (or land on the one asked for)
        const std::string selected = !m.pane.land_on.empty() ? std::exchange(m.pane.land_on, {}) : selected_path(m);
        m.pane.entries = std::move(r.entries);
        (void)select_path(m, selected);
        if (m.pane.fresh_at.count(std::string{file_pane_detail::leaf_of(selected)})) m.pane.preview_path.clear();   // re-read its preview
        return Cmd::batch(pane_preview(m), changed ? pane_refresh_tree(m) : Cmd{});
    }
    m.pane.loading = false;
    // a password host: the terminal is (or will be) logging in, and its login is
    // shared -- wait for it calmly instead of failing; the first list after it lands
    m.pane.awaiting_login = !m.pane.where.empty() && m.pane.host && remote::needs_password(r.error) && !m.cfg.demo;
    m.pane.error = m.pane.awaiting_login ? std::string{} : r.error;
    m.pane.path = r.path;
    if (r.error.empty() || !r.entries.empty()) m.pane.entries = std::move(r.entries);
    if (m.pane.followed.empty() && r.error.empty()) m.pane.followed = r.path;   // a remote login dir, resolved
    m.pane.ui.sel = std::clamp(m.pane.ui.sel, 0, std::max(static_cast<int>(m.pane.entries.size()) - 1, 0));
    if (const std::string want = std::exchange(m.pane.land_on, {}); !want.empty()) (void)select_path(m, want);
    m.pane.preview_path.clear();
    return Cmd::batch(pane_preview(m), pane_refresh_tree(m));
}

App::Cmd App::update(Model& m, PaneOp p) {
    using A = FilePaneAction;
    const FileSort sort_before = m.pane.ui.sort;
    const bool hidden_before = m.pane.ui.show_hidden;
    m.pane.ui.top = m.pane.path;
    const int sel_before = m.pane.ui.sel;
    const std::size_t open_before = m.pane.ui.expanded.size();
    const bool focused_before = m.pane.ui.focused;
    p.op(m.pane.ui);
    // the tree: you moved through it yourself (the selection, a fold) -- it stays where you put it;
    // a cd still moves the >_ mark, and f / the chip follows again
    if (m.cfg.files_tree && m.pane.following && (focused_before || m.pane.ui.focused) &&
        (m.pane.ui.sel != sel_before || m.pane.ui.expanded.size() != open_before) && selected_path(m) != m.pane.followed)
        m.pane.following = false;
    if (m.pane.ui.drag && m.pane.ui.drag->release) {   // let go: where the rows go
        if (m.pane.ui.drag->on) file_pane_drop(m.pane.ui, detail::pane_props(m))(m.pane.ui);
        else m.pane.ui.drag.reset();
    }
    if (m.pane.ui.sort != sort_before) m.cfg.files_sort = static_cast<int>(m.pane.ui.sort);
    if (m.pane.ui.show_hidden != hidden_before) m.cfg.files_hidden = m.pane.ui.show_hidden;
    std::vector<Cmd> cmds;
    const auto toast = [&](std::string title, std::string body, Toast::Kind k) {
        m.toast.card = Toast{.title = std::move(title), .body = std::move(body), .kind = k};
        ++m.toast.serial;
    };
    // typing into the shell is only safe at its prompt
    const auto at_prompt = [&] {
        if (!m.tab().pty) return false;
        if (m.tab().term->alt_screen()) { toast("the shell is busy", "a full-screen program has the terminal", Toast::Kind::info); return false; }
        return true;
    };
    for (auto& a : std::exchange(m.pane.ui.out, {})) {
        switch (a.kind) {
            case A::Kind::list:
                if (!m.cfg.files_tree) m.pane.following = a.path == m.pane.followed;   // the list: browsing elsewhere stops following
                cmds.push_back(pane_list(m, a.path));
                break;
            case A::Kind::layout: {   // tree / list from the panel itself: the setting, saved
                const bool tree = a.path == "tree";
                if (tree == m.cfg.files_tree) break;
                m.cfg.files_tree = tree;
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::save_config, m.cfg, m.env.config_path));
                const Place pl = place_of(m);
                if (!tree) { m.pane.ui.expanded.clear(); m.pane.followed.clear(); m.pane.following = true; cmds.push_back(reveal_shell(m, pl.dir)); break; }
                // back to the tree: its top is the workspace (where the shell began), the shell's folder revealed in it
                m.pane.followed = pl.dir;
                const std::string top = !m.pane.workspace.empty() && (pl.dir == m.pane.workspace || inside(m.pane.workspace, pl.dir)) ? m.pane.workspace : pl.dir;
                m.pane.workspace = top;
                cmds.push_back(pane_list(m, top, false, Hist::keep));
                if (pl.dir != top) { open_down_to(m, pl.dir, cmds); m.pane.reveal = pl.dir; }
                break;
            }
            case A::Kind::follow: {
                // f: show where the shell is (if you browsed away, back into its workspace)
                const Place pl = place_of(m);
                m.pane.following = true;   // following the shell again
                m.pane.followed.clear();
                cmds.push_back(reveal_shell(m, pl.dir));
                if (m.cfg.files_tree && !pl.dir.empty() && pl.dir != m.pane.path && select_path(m, pl.dir)) m.pane.reveal.clear();
                break;
            }
            case A::Kind::cd:
                if (!at_prompt()) break;
                m.tab().input += cd_command(m, a.path) + "\r";
                m.pane.following = true;   // the shell goes there: the list goes with it
                // the shell goes there; its OSC 7 reveals it in the tree (no re-root: the tree is the workspace)
                m.pane.ui.focused = false;
                break;
            case A::Kind::paste:
                if (!at_prompt()) break;
                m.tab().input += shell_quote(m, a.path) + " ";
                m.pane.ui.focused = false;
                break;
            case A::Kind::copy_path:
                toast("copied", a.path, Toast::Kind::info);
                cmds.push_back(WriteClipboard{a.path});
                break;
            case A::Kind::reveal:
                if (m.pane.where.empty() && !m.cfg.demo) cmds.push_back(Cmd::run(fx::reveal, a.path));
                break;
            case A::Kind::open:
                if (m.pane.where.empty()) {
                    // a local file opens in a tab, in the editor; what isn't
                    // text (an image, a binary) goes on to the OS's app when
                    // the read finds it out (FileLoaded)
                    cmds.push_back(update(m, OpenFile{a.path}));
                    break;
                }
                // a remote one too: read and saved over the host's shared connection
                if (m.pane.host) { cmds.push_back(update(m, OpenFile{.path = a.path, .host = m.pane.host})); break; }
                [[fallthrough]];
            case A::Kind::download: {
                if (m.pane.where.empty() || !m.pane.host || m.cfg.demo) break;
                const std::vector<std::string> what = a.paths.empty() ? std::vector<std::string>{a.path} : a.paths;
                for (const auto& f : what) {
                    const std::string name = f.substr(f.find_last_of('/') + 1);
                    m.pane.busy = "Downloading " + (what.size() == 1 ? name : std::to_string(what.size()) + " items") + "\u2026";
                    cmds.push_back(Cmd::task(fx::download, *m.pane.host, m.ssh.book, f, name));
                }
                break;
            }
            case A::Kind::upload:
                if (m.pane.where.empty() || m.cfg.demo) break;
                cmds.push_back(Cmd::task(fx::pick_upload, m.pane.where, a.path));
                break;
            case A::Kind::close:
                m.pane.open = false;
                m.pane.ui.focused = false;
                fit(m);
                break;
            // ── where you have been ──
            case A::Kind::back: case A::Kind::forward: {
                auto& from = a.kind == A::Kind::back ? m.pane.back : m.pane.forward;
                auto& to = a.kind == A::Kind::back ? m.pane.forward : m.pane.back;
                if (from.empty()) break;
                const std::string dir = from.back();
                from.pop_back();
                to.push_back(m.pane.path);
                if (!m.cfg.files_tree) m.pane.following = dir == m.pane.followed;
                cmds.push_back(pane_list(m, dir, false, Hist::keep));
                break;
            }
            case A::Kind::expand:
                cmds.push_back(pane_children(m, a.path));
                break;
            // ── the files themselves ──
            case A::Kind::create: case A::Kind::rename: case A::Kind::trash: case A::Kind::duplicate:
            case A::Kind::move: case A::Kind::undo:
                cmds.push_back(pane_change(m, a));
                break;
            case A::Kind::copy: case A::Kind::cut:
                if (a.paths.empty()) break;
                m.pane.clip = a.paths;
                m.pane.clip_cut = a.kind == A::Kind::cut;
                m.pane.clip_where = m.pane.where;
                m.pane.ui.marked.clear();
                toast(std::string{m.pane.clip_cut ? "Cut " : "Copied "} +
                          (a.paths.size() == 1 ? std::string{file_pane_detail::leaf_of(a.paths[0])} : std::to_string(a.paths.size()) + " items"),
                      "p pastes in the folder you pick", Toast::Kind::info);
                // the paths go on the system clipboard too: paste them into a chat, an editor
                {
                    std::string text;
                    for (const auto& s : a.paths) text += (text.empty() ? "" : "\n") + s;
                    cmds.push_back(WriteClipboard{text});
                }
                break;
            case A::Kind::paste_into: {
                if (m.pane.clip.empty()) { toast("Nothing to paste", "y copies, x cuts", Toast::Kind::info); break; }
                FilePaneAction mv{A::Kind::move, a.path, m.pane.clip, !m.pane.clip_cut};
                cmds.push_back(pane_change(m, mv));
                if (m.pane.clip_cut) m.pane.clip.clear();   // a cut moves once
                break;
            }
            case A::Kind::drop_shell: {
                if (a.paths.empty() || !at_prompt()) break;
                std::string words;
                for (const auto& s : a.paths) words += shell_quote(m, s) + " ";
                m.tab().input += words;
                m.pane.ui.focused = false;
                break;
            }
            case A::Kind::new_tab:
                if (m.pane.where.empty()) { cmds.push_back(new_tab_in(m, a.path)); break; }
                if (m.pane.host) {   // on the host: a login shell that starts in that folder
                    Host h = *m.pane.host;
                    h.command = cd_line(Dialect::posix, a.path) + " && exec \"$SHELL\" -l";
                    cmds.push_back(update(m, ConnectHost{h, Where::new_tab}));
                }
                break;
            case A::Kind::open_external:
                if (m.cfg.demo) break;
                if (m.pane.where.empty()) cmds.push_back(Cmd::run(fx::open_path, a.path));
                else if (m.pane.host) cmds.push_back(Cmd::task(fx::open_remote_external, *m.pane.host, m.ssh.book, a.path));   // fetched, then its app
                break;
            case A::Kind::view:   // the sidebar's switch: another view
                cmds.push_back(show_side(m, std::atoi(a.path.c_str())));
                break;
            case A::Kind::search:   // nothing here matched: ⌘P across the project, with the query typed
                m.pane.ui.filter.clear();
                m.pane.ui.filtering = false;
                m.pane.ui.focused = false;
                cmds.push_back(update(m, QuickOpen{}));
                m.quick.q.set(a.path);
                break;
        }
    }
    cmds.push_back(pane_preview(m));
    return Cmd::batch(std::move(cmds));
}

// ── the files themselves ──

/// Ask a task to make a change (on this machine or the pane's host), or,
/// between machines, to carry the files over sftp. Remote deletes ask first:
/// a server has no Trash.
App::Cmd App::pane_change(Model& m, const mayag::dsl::FilePaneAction& a) {
    using A = FilePaneAction;
    using K = PaneChange::Kind;
    PaneChange c;
    c.from = a.paths;
    c.to = a.path;
    switch (a.kind) {
        case A::Kind::create: c.kind = K::create; break;
        case A::Kind::rename: c.kind = K::rename; break;
        case A::Kind::trash:
            c.kind = K::trash;
            // asked first, every time, here and on a host (cancel is focused: a stray Enter keeps them)
            if (m.pane.ask_delete != a.paths) {
                m.pane.ask_delete = a.paths;
                m.dialog.ask = Ask{.kind = Ask::Kind::delete_remote, .focus = 0};
                return {};
            }
            m.pane.ask_delete.clear();
            break;
        case A::Kind::duplicate: c.kind = K::duplicate; break;
        case A::Kind::move: c.kind = a.copy ? K::copy_into : K::move_into; break;
        case A::Kind::undo:
            if (!m.pane.undo) {
                m.toast.card = Toast{.title = "Nothing to undo", .body = "", .kind = Toast::Kind::info};
                ++m.toast.serial;
                return {};
            }
            c.kind = K::undo;
            c.undo = *std::exchange(m.pane.undo, std::nullopt);
            c.undo_label = m.pane.undo_label;
            if (m.pane.undo_where != m.pane.where) {   // it was made on the other machine: that is where it goes back
                m.toast.card = Toast{.title = "Undo where it was done", .body = "open the pane on " + (m.pane.undo_where.empty() ? std::string{"this machine"} : m.pane.undo_where), .kind = Toast::Kind::info};
                ++m.toast.serial;
                m.pane.undo = c.undo;
                return {};
            }
            break;
        default: return {};
    }
    if (m.cfg.demo) return {};   // shots and the self-test's demo screen never touch disk
    m.pane.busy = a.kind == A::Kind::move && !a.copy ? "Moving\u2026" : a.kind == A::Kind::move ? "Copying\u2026" : std::string{};
    // a paste from the other machine (local <-> host): sftp carries it
    if (a.kind == A::Kind::move && m.pane.clip_where != m.pane.where && a.paths == m.pane.clip) {
        std::optional<Host> from_host, to_host;
        if (!m.pane.clip_where.empty()) if (const auto* h = m.ssh.book.find(m.pane.clip_where)) from_host = *h;
        if (!m.pane.where.empty()) to_host = m.pane.host;
        m.pane.busy = "Copying over sftp\u2026";
        return Cmd::task(fx::pane_transfer, from_host, to_host, m.ssh.book, a.paths, a.path, !a.copy);
    }
    if (m.pane.where.empty()) return Cmd::task(fx::pane_change, c);
    if (!m.pane.host) return {};
    return Cmd::task(fx::pane_change_remote, *m.pane.host, m.ssh.book, c);
}

/// Files from the OS file manager, let go over the window. On the pane: a
/// copy into the folder it shows (an sftp upload when that is a host's). On
/// an editor tab: opened, each in its own tab. On the terminal: their paths,
/// quoted for its shell, typed at the prompt (as any terminal does).
App::Cmd App::update(Model& m, Dropped d) {
    if (d.paths.empty()) return {};
    const auto toast = [&](std::string title, std::string body) {
        m.toast.card = Toast{.title = std::move(title), .body = std::move(body), .kind = Toast::Kind::info};
        ++m.toast.serial;
    };
    if (d.on_pane) {
        if (m.pane.path.empty()) return {};
        if (m.cfg.demo) return {};
        if (m.pane.where.empty()) {
            PaneChange c;
            c.kind = PaneChange::Kind::copy_into;
            c.from = d.paths;
            c.to = m.pane.path;
            m.pane.busy = "Copying\u2026";
            return Cmd::task(fx::pane_change, c);
        }
        if (!m.pane.host) return {};
        m.pane.busy = "Uploading " + std::to_string(d.paths.size()) + (d.paths.size() == 1 ? " file\u2026" : " files\u2026");
        return Cmd::task(fx::pane_transfer, std::optional<Host>{}, m.pane.host, m.ssh.book, d.paths, m.pane.path, false);
    }
    if (m.tab().file) {   // the read task refuses a folder or a binary, as for any open
        std::vector<Cmd> cmds;
        for (const auto& p : d.paths) cmds.push_back(update(m, OpenFile{.path = p}));
        return Cmd::batch(std::move(cmds));
    }
    if (m.tab().page()) return {};
    if (!m.tab().pty) return {};
    if (m.tab().term->alt_screen()) { toast("the shell is busy", "a full-screen program has the terminal"); return {}; }
    std::string words;
    for (const auto& s : d.paths) words += shell_quote(m, s) + " ";
    m.tab().input += words;
    m.pane.ui.focused = false;
    return {};
}

App::Cmd App::update(Model& m, PaneDone d) {
    m.pane.busy.clear();
    const bool here = d.where == m.pane.where;
    if (!d.error.empty()) {
        m.toast.card = Toast{.title = d.title.empty() ? std::string{"Couldn't do that"} : d.title + ", but not all", .body = d.error,
                             .kind = Toast::Kind::error};
        ++m.toast.serial;
    } else if (!d.title.empty()) {
        m.toast.card = Toast{.title = d.title, .body = d.undo.kind != PaneUndo::Kind::none ? "\u2318Z takes it back" : "",
                             .kind = d.undoing ? Toast::Kind::info : Toast::Kind::success,
                             .action = d.undo.kind != PaneUndo::Kind::none ? "undo" : ""};
        ++m.toast.serial;
    }
    if (d.undo.kind != PaneUndo::Kind::none) {
        m.pane.undo = d.undo;
        m.pane.undo_label = d.undo_label;
        m.pane.undo_where = d.where;
    } else if (d.undoing) {
        m.pane.undo.reset();
    }
    if (!here || !m.pane.open) return {};
    // the folder (and the open tree folders) again, landing on what was made
    if (!d.select.empty()) {
        const std::string dir{file_pane_detail::parent(d.select)};
        if (dir != m.pane.path && !m.pane.ui.expanded.count(dir)) {
            // made deeper than what is open (a/b/c.txt): open the way to it
            std::string top = d.select;
            while (!top.empty() && file_pane_detail::parent(top) != m.pane.path && top != m.pane.path) top = file_pane_detail::parent(top);
            if (!top.empty() && top != d.select) {
                for (std::string p = file_pane_detail::parent(d.select); p.size() > m.pane.path.size(); p = file_pane_detail::parent(p))
                    m.pane.ui.expanded.insert(p);
            }
        }
        m.pane.land_on = d.select;
    }
    return Cmd::batch(pane_list(m, m.pane.path, true), pane_refresh_tree(m));
}


}  // namespace hand

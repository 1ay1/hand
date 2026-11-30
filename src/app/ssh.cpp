// hand::App — SSH: the host picker, connecting, reconnecting.

#include "detail.hpp"
#include "fx/fx.hpp"

#include <hand/core/shell.hpp>
#include <hand/core/shellword.hpp>
#include <hand/core/proc.hpp>
#include <hand/ssh/sftp.hpp>

#include <mayag/widget/host_list.hpp>
#include <mayag/widget/ssh.hpp>
#include <mayag/widget/ssh_manager.hpp>
#include <mayag/widget/term_dialog.hpp>
#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {
App::Cmd probe_selected(Model& m);   // below: the selected host's link
}  // namespace

App::Cmd App::update(Model& m, OpenHosts) {
    if (m.ssh.picker.open) { m.ssh.picker.open = false; return {}; }
    if (m.dialog.ask.has_value()) return {};
    m.ssh.picker.open = true;
    m.ssh.picker.query = {};
    m.ssh.picker.sel = 0;
    // read the files fresh (~/.ssh/config may have changed since launch); the
    // picker shows the book it has until they land, a moment later
    m.ssh.sources = detail::host_sources(m);
    if (m.cfg.demo) return {};
    return Cmd::run(fx::load_hosts, m.ssh.sources, false);
}

App::Cmd App::update(Model& m, HostsKey k) {
    const auto ranked = picker_rank(m);
    const int n = static_cast<int>(ranked.size());
    const bool adhoc = n == 0 && parse_destination(m.ssh.picker.query.text).has_value();
    const int total = n + (adhoc ? 1 : 0);
    const auto chosen = [&]() -> const Host* {
        if (n == 0) return nullptr;
        return &m.ssh.book.hosts[static_cast<std::size_t>(ranked[static_cast<std::size_t>(std::clamp(m.ssh.picker.sel, 0, n - 1))])];
    };
    const Mods md = k.mods;
    if (k.key == Key::escape) { m.ssh.picker.open = false; return {}; }
    if (k.key == Key::enter) {
        // enter: a new tab; alt+enter: here (only from a plain shell prompt)
        if (const Host* h = chosen()) return update(m, ConnectHost{*h, md.alt ? Where::this_tab : Where::new_tab});
        if (adhoc) return update(m, ConnectTyped{});
        return {};
    }
    if (md.ctrl && !md.shift && k.key == Key::s) {   // pin / unpin
        if (const Host* h = chosen()) {
            const std::string alias = h->alias;
            const bool to = !h->pinned;
            Cmd saved = m.cfg.demo ? Cmd{} : Cmd::run(fx::set_pinned, m.ssh.sources, *h, to);
            for (auto& x : m.ssh.book.hosts) if (x.alias == alias) x.pinned = to;
            // follow the host to its new place in the list
            const auto r2 = picker_rank(m);
            for (std::size_t i = 0; i < r2.size(); ++i)
                if (m.ssh.book.hosts[static_cast<std::size_t>(r2[i])].alias == alias) m.ssh.picker.sel = static_cast<int>(i);
            return saved;
        }
        return {};
    }
    if (md.ctrl && !md.shift && k.key == Key::y) {   // the command, for a script or a teammate
        if (const Host* h = chosen()) {
            const std::string cmd = ssh_command(*h);
            m.toast.card = Toast{.title = "copied", .body = cmd, .kind = Toast::Kind::info};
            ++m.toast.serial;
            return WriteClipboard{cmd};
        }
        return {};
    }
    if (md.ctrl && !md.shift && k.key == Key::e) {   // ~/.ssh/config in your editor, in a new tab
        m.ssh.picker.open = false;
        Cmd opened = update(m, NewTab{});
        if (m.tab().launch || m.tab().pty) {   // typed once its shell is up (the drain holds it till then)
            // quoted for the shell that reads it (PowerShell, cmd, sh: one rule)
            const Dialect d = shell_dialect(m.cfg.shell.empty() ? m.env.shell : m.cfg.shell);
            m.tab().input += m.env.editor + " " + quote_word(d, m.ssh.sources.ssh_config) + "\r";
        }
        return opened;
    }
    if (k.key == Key::down || (k.key == Key::tab && !md.shift) || (md.ctrl && k.key == Key::n)) {
        if (total > 0) m.ssh.picker.sel = (m.ssh.picker.sel + 1) % total;
        return {};
    }
    if (k.key == Key::up || (md.ctrl && k.key == Key::p) || (md.shift && k.key == Key::tab)) {
        if (total > 0) m.ssh.picker.sel = (m.ssh.picker.sel - 1 + total) % total;
        return {};
    }
    if (k.key == Key::page_down) { m.ssh.picker.sel = std::min(m.ssh.picker.sel + 8, std::max(total - 1, 0)); return {}; }
    if (k.key == Key::page_up) { m.ssh.picker.sel = std::max(m.ssh.picker.sel - 8, 0); return {}; }
    if (m.ssh.picker.query.handle_key(k.key, md)) m.ssh.picker.sel = 0;
    return {};
}

App::Cmd App::update(Model& m, ConnectHost c) {
    m.ssh.picker.open = false;
    Cmd used = m.cfg.demo ? Cmd{} : Cmd::run(fx::record_use, m.ssh.sources, c.host, unix_now(m));
    for (auto& x : m.ssh.book.hosts)
        if (x.alias == c.host.alias) { ++x.uses; x.last = unix_now(m); }
    // here: type it at this tab's prompt (scrollback and cwd stay); only when
    // the tab is a quiet local shell -- never into a running program
    if (c.where == Where::this_tab && m.tab().pty && !m.tab().link.launched && busy_of(m, m.tab(), nullptr).empty() && !remote_of(m.tab())) {
        m.tab().input += m.tab().term->encode_paste(ssh_command(c.host)) + "\r";
        return used;
    }
    const bool first_split = m.tab_count() == 1 && !m.cfg.strip_always();
    // beside the current tab, not at the end: it belongs to what you were doing
    const std::size_t at = m.tabs.insert(m.active() + 1, spawn_ssh(m, c.host));
    m.strip.switch_dir = 1;
    activate(m, at);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    if (first_split && !m.cfg.motion) m.strip.t = 1.0f;
    fit(m);
    return Cmd::batch(std::move(used), SetTitle{c.host.alias});
}

App::Cmd App::update(Model& m, ConnectTyped) {
    auto h = parse_destination(m.ssh.picker.query.text);
    if (!h) return {};
    // a typed name that is an alias after all (the picker matched nothing fuzzy, but exact wins)
    if (const Host* b = m.ssh.book.find(h->alias)) return update(m, ConnectHost{*b});
    return update(m, ConnectHost{*h});
}

App::Cmd App::update(Model& m, ToggleManager) { m.ssh.picker.open = false; return show_side(m, 1, true); }   // from the picker too: it gives way

/// The host manager as a tab of its own (editing, import, files, tunnels):
/// opened beside you, brought to the front if it is open elsewhere, closed
/// when you are on it -- like the settings.
App::Cmd App::update(Model& m, OpenManager) {
    if (m.dialog.ask.has_value()) return {};
    m.ssh.picker.open = false;
    std::optional<std::size_t> at;
    for (std::size_t i = 0; i < m.tab_count(); ++i) if (m.at(i).hosts) at = i;
    if (at && *at == m.active()) return update(m, CloseTab{TabIndex{*at}, Confirm::given});   // on it: done
    if (at) {   // open behind: to the front, as you left it
        m.strip.switch_dir = *at > m.active() ? 1 : -1;
        activate(m, *at);
        m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
        m.pane.ui.focused = m.pane.hosts.focused = false;
        fit(m);
        m.ssh.manager.probed.clear();
        return Cmd::batch(SetTitle{"Hosts"}, update(m, TunnelProbe{}), probe_selected(m));
    }
    // the files may have changed since launch (or since the picker read them):
    // re-read with PuTTY's and MobaXterm's sessions; they land a moment later
    m.ssh.sources = detail::host_sources(m);
    m.ssh.manager.ui.import_open = false;
    m.ssh.manager.ui.tab = 0;
    m.ssh.manager.ui.close = false;
    m.ssh.manager.ui.out.clear();
    m.ssh.manager.ui.filter.clear();
    m.ssh.manager.ui.filtering = false;
    m.ssh.manager.ui.editing = false;
    m.ssh.manager.ui.confirm_delete = false;
    // start on the host this tab talks to, else the best-ranked one
    const auto hosts = picker_hosts(m);
    m.ssh.manager.ui.sel = -1;
    if (m.tab().remote)
        for (std::size_t i = 0; i < m.ssh.book.hosts.size(); ++i)
            if (m.ssh.book.hosts[i].alias == m.tab().remote->alias) m.ssh.manager.ui.sel = static_cast<int>(i);
    if (m.ssh.manager.ui.sel < 0) {
        const auto r = rank_hosts(hosts, "", unix_now(m));
        m.ssh.manager.ui.sel = r.empty() ? 0 : r.front();
    }
    Session se;
    se.sid = m.session_ids.next();
    se.opened_at = m.time;
    se.term = std::make_shared<Term>(2, 1, m.palette, 0, m.env.entropy ^ se.sid.get());   // a blank screen for every "active tab" query
    se.title = "Hosts";
    se.hosts = true;
    const bool first_split = m.tab_count() == 1 && !m.cfg.strip_always();
    const std::size_t idx = m.tabs.insert(m.active() + 1, std::move(se));
    m.strip.switch_dir = 1;
    activate(m, idx);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    if (first_split && !m.cfg.motion) m.strip.t = 1.0f;
    m.pane.ui.focused = m.pane.hosts.focused = false;
    fit(m);
    Cmd load = m.cfg.demo ? Cmd{} : Cmd::run(fx::load_hosts, m.ssh.sources, true);
    m.ssh.manager.probed.clear();   // each opening asks afresh
    return Cmd::batch(std::move(load), SetTitle{"Hosts"}, update(m, TunnelProbe{}), probe_selected(m));   // tunnel status and the host's link from the first frame
}

namespace {
using Sk = Sink<App::Msg>;
/// What the Files tab shows of the full listing: dotfiles only on request.
void refilter(Model& m) {
    m.ssh.manager.files.entries.clear();
    for (const auto& e : m.ssh.manager.files_all)
        if (m.ssh.manager.ui.show_hidden || e.name.empty() || e.name[0] != '.') m.ssh.manager.files.entries.push_back(e);
    m.ssh.manager.ui.files_sel = std::clamp(m.ssh.manager.ui.files_sel, 0, std::max(static_cast<int>(m.ssh.manager.files.entries.size()) - 1, 0));
}
App::Cmd list_files(Model& m, const Host& h, std::string path) {
    if (m.ssh.manager.files.alias != h.alias) m.ssh.manager.files = SshFilesView{.alias = h.alias};
    m.ssh.manager.files.loading = true;
    m.ssh.manager.files.error.clear();
    if (m.cfg.demo) return {};
    return App::Cmd::task(fx::list_remote_files, h, m.ssh.book, std::move(path));
}
std::string base_name(const std::string& p) {
    std::string s = p;
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s.substr(s.rfind('/') == std::string::npos ? 0 : s.rfind('/') + 1);
}
/// A host's files, the hand way (docs/VISION.md, rule 8): a terminal on it --
/// the one open already, else a new connection -- with its panel showing.
/// Files never float free of a shell.
App::Cmd files_on(Model& m, const Host& h) {
    std::vector<App::Cmd> cmds;
    std::optional<std::size_t> on;
    for (std::size_t i = 0; i < m.tab_count(); ++i)
        if (const auto& r = remote_of(m.at(i)); r && r->alias == h.alias && !m.at(i).link.dropped && !m.at(i).file) { on = i; break; }
    if (on) cmds.push_back(App::update(m, App::SelectTab{TabIndex{*on}}));
    else cmds.push_back(App::update(m, App::ConnectHost{h, App::Where::new_tab}));
    cmds.push_back(App::show_side(m, 0, false));
    m.pane.ui.focused = true; m.pane.hosts.focused = false;   // the files have the keyboard
    return App::Cmd::batch(std::move(cmds));
}

/// The selected host's link, probed once per selection: picking a host (the
/// keyboard, a click, opening the manager on it) shows whether it answers and
/// in how many ms -- and brings its shared connection up, so Connect after
/// that is instant. Only the host you look at, never the whole book: a
/// manager must not ssh to forty machines because you opened it.
App::Cmd probe_selected(Model& m) {
    auto& mg = m.ssh.manager;
    if (!mg.open || m.cfg.demo || mg.ui.sel < 0 || mg.ui.sel >= static_cast<int>(m.ssh.book.hosts.size())) return {};
    const Host& h = m.ssh.book.hosts[static_cast<std::size_t>(mg.ui.sel)];
    if (h.alias == mg.probed) return {};
    mg.probed = h.alias;
    auto& l = mg.links[h.alias];
    if (l.state != SshHost::Link::up) l.state = SshHost::Link::probing;   // a known-up host keeps its number while re-asked
    return App::Cmd::task(TaskKey{"ssh.probe"}, fx::probe_link, h, m.ssh.book);
}
}  // namespace

App::Cmd App::update(Model& m, Manager p) {
    using A = SshManagerAction;
    const bool hidden_before = m.ssh.manager.ui.show_hidden;
    p.op(m.ssh.manager.ui);
    if (m.ssh.manager.ui.show_hidden != hidden_before) refilter(m);
    std::vector<Cmd> cmds;
    cmds.push_back(probe_selected(m));
    for (auto& a : std::exchange(m.ssh.manager.ui.out, {})) {
        const bool known = a.host >= 0 && a.host < static_cast<int>(m.ssh.book.hosts.size());
        switch (a.kind) {
            case A::Kind::connect:
            case A::Kind::connect_here:
                if (!known) break;
                // a new tab beside the hosts tab (it has no shell to type into); the hosts stay open behind
                cmds.push_back(update(m, ConnectHost{m.ssh.book.hosts[static_cast<std::size_t>(a.host)], a.kind == A::Kind::connect_here ? Where::this_tab : Where::new_tab}));
                break;
            case A::Kind::pin: {
                if (!known) break;
                Host& h = m.ssh.book.hosts[static_cast<std::size_t>(a.host)];
                h.pinned = !h.pinned;
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::set_pinned, m.ssh.sources, h, h.pinned));
                break;
            }
            case A::Kind::copy_command: {
                if (!known) break;
                const std::string cmd = ssh_command(m.ssh.book.hosts[static_cast<std::size_t>(a.host)]);
                m.toast.card = Toast{.title = "copied", .body = cmd, .kind = Toast::Kind::info};
                ++m.toast.serial;
                cmds.push_back(WriteClipboard{cmd});
                break;
            }
            case A::Kind::save: {
                // the draft back into a Host: a new one is hand's own; an
                // existing one keeps where it came from
                const SshHost& d = a.draft;
                Host h = known ? m.ssh.book.hosts[static_cast<std::size_t>(a.host)] : Host{};
                if (!known) h.source = HostSource::saved;
                if (h.editable()) {
                    h.alias = d.alias; h.hostname = d.hostname; h.user = d.user; h.port = d.port;
                    h.jump = d.jump; h.identity = d.identity;
                    if (h.source == HostSource::history) h.source = HostSource::saved;
                }
                h.env = static_cast<HostEnv>(d.env);
                h.env_set = d.env != SshHost::Env::none;
                if (!h.env_set) h.env = guess_env(h.alias, h.hostname);
                h.tags = d.tags; h.forwards = d.forwards; h.command = d.command; h.folder = d.folder;
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::save_host, m.ssh.sources, h, a.old_alias));
                if (known) m.ssh.book.hosts[static_cast<std::size_t>(a.host)] = h;
                else m.ssh.book.hosts.push_back(h);
                // stay on it (a rename or a new host moves it in the list)
                for (std::size_t i = 0; i < m.ssh.book.hosts.size(); ++i)
                    if (m.ssh.book.hosts[i].alias == h.alias) m.ssh.manager.ui.sel = static_cast<int>(i);
                m.toast.card = Toast{.title = known ? "saved" : "host added", .body = h.alias, .kind = Toast::Kind::success};
                ++m.toast.serial;
                break;
            }
            case A::Kind::remove: {
                if (!known) break;
                const Host h = m.ssh.book.hosts[static_cast<std::size_t>(a.host)];
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::remove_host, m.ssh.sources, h.alias));
                if (h.editable()) {
                    m.ssh.book.hosts.erase(m.ssh.book.hosts.begin() + a.host);
                    m.ssh.manager.ui.sel = std::min(m.ssh.manager.ui.sel, static_cast<int>(m.ssh.book.hosts.size()) - 1);
                } else {
                    // a ~/.ssh/config host stays; only hand's notes on it go
                    Host& x = m.ssh.book.hosts[static_cast<std::size_t>(a.host)];
                    x.pinned = false; x.tags.clear(); x.forwards.clear(); x.command.clear();
                    x.env_set = false; x.env = guess_env(x.alias, x.hostname);
                }
                m.toast.card = Toast{.title = h.editable() ? "host deleted" : "notes forgotten", .body = h.alias, .kind = Toast::Kind::info};
                ++m.toast.serial;
                break;
            }
            case A::Kind::save_folder: {
                Folder f{a.folder.name, a.folder.user, a.folder.jump, a.folder.identity, a.folder.port};
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::save_folder, m.ssh.sources, f, a.old_alias));
                std::erase_if(m.ssh.book.folders, [&](const Folder& x) { return x.name == f.name || (!a.old_alias.empty() && x.name == a.old_alias); });
                m.ssh.book.folders.push_back(f);
                if (!a.old_alias.empty() && a.old_alias != f.name)   // a rename moves its hosts
                    for (auto& h : m.ssh.book.hosts) {
                        if (h.folder == a.old_alias) h.folder = f.name;
                        else if (h.folder.rfind(a.old_alias + "/", 0) == 0) h.folder = f.name + h.folder.substr(a.old_alias.size());
                    }
                m.toast.card = Toast{.title = "folder saved", .body = f.name, .kind = Toast::Kind::success};
                ++m.toast.serial;
                break;
            }
            case A::Kind::remove_folder:
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::remove_folder, m.ssh.sources, a.old_alias));
                std::erase_if(m.ssh.book.folders, [&](const Folder& x) { return x.name == a.old_alias; });
                m.toast.card = Toast{.title = "folder settings removed", .body = a.old_alias + ": its hosts keep their own", .kind = Toast::Kind::info};
                ++m.toast.serial;
                break;
            case A::Kind::import_source: {
                if (a.host < 0 || a.host >= static_cast<int>(m.ssh.manager.imports.size())) break;
                const auto& src = m.ssh.manager.imports[static_cast<std::size_t>(a.host)];
                int added = 0;
                for (Host h : src.hosts) {
                    if (m.ssh.book.find(h.alias)) continue;   // already here (same name): theirs wins
                    h.env = guess_env(h.alias, h.hostname);
                    if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::save_host, m.ssh.sources, h, std::string{}));
                    m.ssh.book.hosts.push_back(std::move(h));
                    ++added;
                }
                m.toast.card = Toast{.title = added ? "imported" : "nothing new",
                                .body = added ? std::to_string(added) + (added == 1 ? " host" : " hosts") + " from " + src.name + ", in folder " + src.name
                                              : "every " + src.name + " session is here already",
                                .kind = added ? Toast::Kind::success : Toast::Kind::info};
                ++m.toast.serial;
                break;
            }
            case A::Kind::open_url:
                cmds.push_back(update(m, OpenUrl{a.path}));
                break;
            case A::Kind::files_open:   // the Files tab: the host's files are a terminal's there, not a second browser
                if (known) {
                    m.ssh.manager.ui.tab = 0;
                    cmds.push_back(files_on(m, m.ssh.book.hosts[static_cast<std::size_t>(a.host)]));
                }
                break;
            case A::Kind::files_copy_path:
                m.toast.card = Toast{.title = "copied", .body = a.path, .kind = Toast::Kind::info};
                ++m.toast.serial;
                cmds.push_back(WriteClipboard{a.path});
                break;
            case A::Kind::files_terminal: {
                if (!known) break;
                // a tab that starts in that directory: cd, then the login shell
                Host h = m.ssh.book.hosts[static_cast<std::size_t>(a.host)];
                h.command = cd_line(Dialect::posix, a.path) + " && exec \"$SHELL\" -l";   // the remote shell
                cmds.push_back(update(m, ConnectHost{h, Where::new_tab}));
                break;
            }
            case A::Kind::files_get: {
                if (!known || m.cfg.demo) break;
                const Host& h = m.ssh.book.hosts[static_cast<std::size_t>(a.host)];
                m.ssh.manager.files.busy = "Downloading " + base_name(a.path) + "\u2026";
                cmds.push_back(Cmd::task(fx::download, h, m.ssh.book, a.path, base_name(a.path)));
                break;
            }
            case A::Kind::files_put: {
                if (!known || m.cfg.demo) break;
                cmds.push_back(Cmd::task(fx::pick_upload, m.ssh.book.hosts[static_cast<std::size_t>(a.host)].alias, a.path));
                break;
            }
            case A::Kind::files_mkdir:
                break;   // not offered yet
        }
    }
    if (std::exchange(m.ssh.manager.ui.close, false))   // esc on the list: done with the hosts tab
        for (std::size_t i = 0; i < m.tab_count(); ++i)
            if (m.at(i).hosts) { cmds.push_back(update(m, CloseTab{TabIndex{i}, Confirm::given})); break; }
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, FilesListed r) {
    if (m.ssh.manager.files.alias != r.alias) return {};   // another host since
    if (m.ssh.manager.files.path != r.path) { m.ssh.manager.ui.files_sel = 0; m.ssh.manager.ui.files_scroll.offset.y = 0.0f; }
    m.ssh.manager.files.path = r.path;
    m.ssh.manager.files.loading = false;
    m.ssh.manager.files.error = r.error;
    if (r.error.empty() || !r.entries.empty()) m.ssh.manager.files_all = std::move(r.entries);
    refilter(m);
    return {};
}

App::Cmd App::update(Model& m, FilesDone d) {
    if (m.ssh.manager.files.alias == d.alias) m.ssh.manager.files.busy.clear();
    if (m.pane.where == d.alias) m.pane.busy.clear();
    m.toast.card = d.error.empty() ? Toast{.title = d.title, .body = d.reveal.empty() ? d.alias : d.reveal, .kind = Toast::Kind::success}
                              : Toast{.title = "transfer failed", .body = d.error, .kind = Toast::Kind::error};
    ++m.toast.serial;
    std::vector<Cmd> cmds;
    if (d.error.empty() && !d.refresh_path.empty() && m.pane.open && m.pane.where == d.alias && m.pane.path == d.refresh_path)
        cmds.push_back(update(m, PaneOp{FilePaneOp{[p = d.refresh_path](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::list, p}); }}}));
    if (d.error.empty() && !d.refresh_path.empty() && m.ssh.manager.files.alias == d.alias)
        if (const Host* h = m.ssh.book.find(d.alias)) cmds.push_back(list_files(m, *h, d.refresh_path));
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, UploadPicked u) {
    if (u.files.empty()) return {};
    const Host* h = m.ssh.book.find(u.alias);
    if (!h && m.pane.host && m.pane.host->alias == u.alias) h = &*m.pane.host;
    if (!h) return {};
    if (m.ssh.manager.files.alias == u.alias) m.ssh.manager.files.busy = "Uploading " + std::to_string(u.files.size()) + (u.files.size() == 1 ? " file\u2026" : " files\u2026");
    if (m.pane.where == u.alias) m.pane.busy = "Uploading " + std::to_string(u.files.size()) + (u.files.size() == 1 ? " file\u2026" : " files\u2026");
    return Cmd::task(fx::upload, *h, m.ssh.book, u.dir, u.files);
}

App::Cmd App::update(Model& m, TunnelProbe) {
    if (!m.ssh.manager.open || m.cfg.demo) return {};
    return Cmd::task(fx::tunnel_scan);
}

App::Cmd App::update(Model& m, TunnelScan s) {
    m.ssh.manager.ports = std::move(s.ports);
    m.ssh.manager.port_owners = std::move(s.owners);
    m.ssh.manager.ports_known = s.known;
    return {};
}

App::Cmd App::update(Model& m, LinkProbed p) {
    auto& l = m.ssh.manager.links[p.alias];
    l.state = p.up ? SshHost::Link::up : SshHost::Link::down;
    l.rtt_ms = p.up ? p.rtt_ms : -1;
    l.error = std::move(p.error);
    return {};
}

/// The connected ssh tab in front: one round trip over its shared
/// connection (no new login; an exec of `true`), shown on the tab.
App::Cmd App::update(Model& m, TabLinkProbe) {
    const Session& se = m.tab();
    const auto& r = remote_of(se);
    if (m.cfg.demo || !r || !se.link.launched || se.link.dropped || !se.link.answered) return {};
    const Host h = m.ssh.book.find(r->alias) ? *m.ssh.book.find(r->alias) : *r;
    return Cmd::task(TaskKey{"ssh.tabprobe"}, fx::probe_link, h, m.ssh.book);
}

App::Cmd App::update(Model& m, HostsLoaded h) {
    m.ssh.book = std::move(h.book);
    if (h.imports) m.ssh.manager.imports = std::move(*h.imports);
    // keep the picker and the manager on sane rows of the new book
    const int n = static_cast<int>(m.ssh.book.hosts.size());
    m.ssh.manager.ui.sel = std::clamp(m.ssh.manager.ui.sel, 0, std::max(n - 1, 0));
    return {};
}

App::Cmd App::update(Model& m, Reconnect r) {
    const auto found = r.sid == kNoSession ? std::optional{m.active()} : m.tabs.find(r.sid);
    if (!found) return {};
    Session& se = m.at(*found);
    if (!se.link.dropped || !se.remote) return {};
    if (r.sid == kNoSession) se.link.attempts = 0;   // asked for now: the schedule starts over
    se.link.retry_at = -1.0;
    (void)se.term->feed("\r\n\x1b[2m\u21C4 reconnecting to " + se.remote->alias + "\u2026\x1b[0m\r\n");
    se.sid = m.session_ids.next();   // a new reader stream for the new pty
    // a live terminal at once: a host that asks for a password (or a 2FA
    // code) on the way back in gets its keys. A try that fails within
    // seconds comes back as Exited 255 and backs off (session.cpp).
    start_ssh(m, se, *se.remote);   // clears `dropped`: the terminal is live again (attempts remember the backoff)
    se.grid_key = 0;
    if (*found == m.active()) settle_scroll(m);
    return {};
}

App::Cmd App::update(Model& m, RetryTick) {
    std::vector<Cmd> cmds;
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        Session& se = m.at(i);
        if (se.link.dropped && se.link.retry_at >= 0.0 && m.time >= se.link.retry_at && !se.pty && !se.launch && !se.starting)
            cmds.push_back(update(m, Reconnect{se.sid}));
    }
    return Cmd::batch(std::move(cmds));
}


// ── the sidebar's hosts ─────────────────────────────────────────────────────

namespace detail {
std::vector<SideTab> side_views() {
    return {{Icon::files, "Files (ctrl+shift+e)"}, {Icon::server, "Hosts (ctrl+shift+h)"}};
}
HostListProps hosts_props(const Model& m) {
    HostListProps p;
    p.hosts = picker_hosts(m);
    p.now = unix_now(m);
    p.width = m.pane.width;
    p.left = m.cfg.files_left;
    p.title_h = std::clamp(m.cfg.tab_height, 22.0f, 60.0f);
    p.window_controls = pane_holds_corner(m);
    p.views = side_views();
    p.view = 1;
    p.text_size = m.font_size;
    return p;
}
}  // namespace detail

namespace {
/// The book's index of `alias` (-1: not in it).
int book_index(const Model& m, const std::string& alias) {
    for (std::size_t i = 0; i < m.ssh.book.hosts.size(); ++i) if (m.ssh.book.hosts[i].alias == alias) return static_cast<int>(i);
    return -1;
}
/// The host under the list's selection ("" none).
std::string hosts_selected(const Model& m) {
    const auto p = hosts_props(m);
    const auto rows = host_list_rows(p, m.pane.hosts);
    const int s = m.pane.hosts.sel;
    if (s < 0 || s >= static_cast<int>(rows.size()) || rows[static_cast<std::size_t>(s)].header) return {};
    return p.hosts[static_cast<std::size_t>(rows[static_cast<std::size_t>(s)].host)].alias;
}
/// The selected host's link, probed once per selection (as the manager does):
/// whether it answers and in how many ms -- and its shared connection comes
/// up, so connecting after that is instant. Never the whole book.
App::Cmd probe_hosts_selected(Model& m) {
    if (m.cfg.demo || !m.pane.open || m.pane.view != PaneModel::View::hosts) return {};
    const std::string a = hosts_selected(m);
    const int i = book_index(m, a);
    if (i < 0 || a == m.pane.hosts_probed) return {};
    m.pane.hosts_probed = a;
    auto& l = m.ssh.manager.links[a];
    if (l.state != SshHost::Link::up) l.state = SshHost::Link::probing;
    return App::Cmd::task(TaskKey{"ssh.probe"}, fx::probe_link, m.ssh.book.hosts[static_cast<std::size_t>(i)], m.ssh.book);
}
}  // namespace

App::Cmd App::hosts_shown(Model& m) {
    // the files may have changed since the picker read them: re-read
    m.ssh.sources = detail::host_sources(m);
    Cmd load = m.cfg.demo ? Cmd{} : Cmd::run(fx::load_hosts, m.ssh.sources, false);
    // start on the host this tab talks to
    if (const auto& r = remote_of(m.tab())) {
        const auto p = hosts_props(m);
        const auto rows = host_list_rows(p, m.pane.hosts);
        for (std::size_t q = 0; q < rows.size(); ++q)
            if (!rows[q].header && p.hosts[static_cast<std::size_t>(rows[q].host)].alias == r->alias) m.pane.hosts.sel = static_cast<int>(q);
    }
    m.pane.hosts_probed.clear();   // each showing asks afresh
    return Cmd::batch(std::move(load), update(m, TunnelProbe{}), probe_hosts_selected(m));
}

App::Cmd App::update(Model& m, HostsOp o) {
    using A = HostListAction;
    o.op(m.pane.hosts);
    m.pane.ui.focused = m.pane.hosts.focused;   // the sidebar's keyboard: one flag, either view
    std::vector<Cmd> cmds;
    cmds.push_back(probe_hosts_selected(m));
    for (auto& a : std::exchange(m.pane.hosts.out, {})) {
        const int i = book_index(m, a.alias);
        const Host* h = i >= 0 ? &m.ssh.book.hosts[static_cast<std::size_t>(i)] : nullptr;
        switch (a.kind) {
            case A::Kind::connect: {
                if (!h) break;
                // already connected: its tab, not a second login (⌥ for another)
                for (std::size_t t = 0; t < m.tab_count(); ++t) {
                    const auto& r = m.at(t).remote;
                    if (r && r->alias == h->alias && !m.at(t).link.dropped) {
                        cmds.push_back(update(m, SelectTab{TabIndex{t}}));
                        m.pane.ui.focused = m.pane.hosts.focused = false;
                        h = nullptr;
                        break;
                    }
                }
                if (!h) break;
                [[fallthrough]];
            }
            case A::Kind::connect_new:
                if (!h) break;
                cmds.push_back(update(m, ConnectHost{*h, Where::new_tab}));
                m.pane.ui.focused = m.pane.hosts.focused = false;   // the new tab has the keyboard
                break;
            case A::Kind::connect_here:
                if (!h) break;
                cmds.push_back(update(m, ConnectHost{*h, Where::this_tab}));
                m.pane.ui.focused = m.pane.hosts.focused = false;
                break;
            case A::Kind::browse: {   // its files: those of a terminal on it (docs/VISION.md, rule 8)
                if (!h) break;
                cmds.push_back(files_on(m, *h));
                break;
            }
            case A::Kind::pin:
                if (!h) break;
                m.ssh.book.hosts[static_cast<std::size_t>(i)].pinned = !h->pinned;
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::set_pinned, m.ssh.sources, m.ssh.book.hosts[static_cast<std::size_t>(i)],
                                                         m.ssh.book.hosts[static_cast<std::size_t>(i)].pinned));
                break;
            case A::Kind::copy_command: {
                if (!h) break;
                const std::string cmd = ssh_command(*h);
                m.toast.card = Toast{.title = "copied", .body = cmd, .kind = Toast::Kind::info};
                ++m.toast.serial;
                cmds.push_back(WriteClipboard{cmd});
                break;
            }
            case A::Kind::edit: case A::Kind::remove: case A::Kind::add: case A::Kind::import: {
                // the hosts tab does these: brought up (never toggled away), on that host
                if (!m.tab().hosts) cmds.push_back(update(m, OpenManager{}));
                if (!m.tab().hosts) break;   // a question is open
                m.pane.ui.focused = m.pane.hosts.focused = false;   // the tab has the keyboard
                auto& ui = m.ssh.manager.ui;
                const auto hosts = picker_hosts(m);
                if (a.kind == A::Kind::add) ssh_manager_ops::begin_edit(ui, hosts, -1);
                else if (a.kind == A::Kind::import) ui.import_open = true;
                else if (i >= 0) {
                    ui.sel = i;
                    if (a.kind == A::Kind::edit) ssh_manager_ops::begin_edit(ui, hosts, i);
                    else ui.confirm_delete = true;
                }
                break;
            }
            case A::Kind::reload:
                m.ssh.sources = detail::host_sources(m);
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::load_hosts, m.ssh.sources, false));
                m.pane.hosts_probed.clear();
                break;
            case A::Kind::close:
                m.pane.open = false;
                m.pane.ui.focused = m.pane.hosts.focused = false;
                fit(m);
                break;
            case A::Kind::view:
                cmds.push_back(show_side(m, std::atoi(a.alias.c_str())));
                break;
        }
    }
    return Cmd::batch(std::move(cmds));
}

}  // namespace hand

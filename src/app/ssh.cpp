// hand::App — ssh: the hosts page (ctrl+shift+h), connecting, reconnecting.
//
// The hosts page is a tab like the settings: every host in ~/.ssh/config,
// known_hosts and hosts.vibe, organised and editable (mayag's ssh_manager).
// Picking one opens ssh as a tab's program -- a tab of its own, a pane
// beside the one you came from, or typed at that tab's prompt.
//
// An ssh tab is a tab like any other: it lives in the keeper (tabs.keep), so
// closing the window ends nothing and the next window adopts it; a new tab
// or a split from it is another shell on the same machine, in the same
// folder (ssh.follow), over the same shared connection (ssh.multiplex: it
// opens at once, with no second password). When the link drops (ssh exits
// 255) the tab stays with its scrollback and reconnects on a schedule.

#include "detail.hpp"

#include <hand/core/text.hpp>
#include "fx/fx.hpp"

#include <hand/ssh/remote.hpp>

#include <mayag/widget/ssh.hpp>
#include <mayag/widget/ssh_forward.hpp>
#include <mayag/widget/ssh_manager.hpp>
#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <cmath>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

// ── queries ──────────────────────────────────────────────────────────────────

namespace detail {

HostSources host_sources(const Model& m) {
    // ~/.ssh under the run's home; hosts.vibe beside hand.vibe (paths only: nothing is read here)
    HostSources s{.read_known = m.cfg.ssh_known_hosts};
    const std::string& cp = m.env.config_path;
    if (cp.empty()) {   // a scripted run reads none of the user's files (and writes none: no store)
        s.ssh_config = s.known_hosts = "\x01none";
        return s;
    }
    const auto slash = cp.find_last_of("/\\");
    s.store = (slash == std::string::npos ? std::string{} : cp.substr(0, slash + 1)) + "hosts.vibe";
    if (!m.env.home.empty()) {
        s.ssh_config = m.env.home + "/.ssh/config";
        s.known_hosts = m.env.home + "/.ssh/known_hosts";
    }
    return s;
}

HostEnv remote_env(const Model& m, const Host& h) {
    if (h.env != HostEnv::none) return h.env;
    if (const Host* b = m.ssh.book.find(h.alias)) return b->env;
    return guess_env(h.alias, h.hostname);
}

std::int64_t unix_now(const Model& m) { return m.wall_ms / 1000; }

double link_clock(const Model& m) { return std::chrono::duration<double>(m.now - m.began).count(); }

std::string remote_cwd(const Model& m, const Session& se) {
    if (!se.term || (!se.remote && se.place.empty())) return {};
    // the far shell's OSC 7 names its machine; an older one from the local
    // shell this ssh was typed in names this one, and says nothing about there
    const std::string host = se.term->cwd_host();
    if (!host.empty() && host != "localhost" && host != m.env.host_name) return se.term->cwd();
    // a tab kept there, its shell silent (no integration): its keeper knows where it is
    if (const kept::Row* k = se.place.empty() ? nullptr : kept_row(m, se)) return k->cwd;
    return {};
}

std::string link_line(const Model& m, const Session& se) {
    if (!se.remote) return {};
    const Host& r = *se.remote;
    if (const auto* pl = place_down(m, se))   // kept there: the work goes on, whatever the link
        return pl->now.state == kept::PlaceNow::State::failed ? "unreachable \u00B7 still running there" : "reconnecting\u2026 \u00B7 still running there";
    if (taken_elsewhere(m, se)) return "open " + shown_where(m, se);
    if (se.link.dropped) return se.link.retry_at >= 0.0 ? "reconnecting\u2026" : "disconnected";
    if (se.link.launched && !se.link.answered) return "connecting\u2026";
    std::string s = (r.user.empty() ? "" : r.user + "@") + (r.hostname.empty() ? r.alias : r.hostname);
    if (const auto l = m.ssh.manager.links.find(r.alias); l != m.ssh.manager.links.end() && l->second.state == SshHost::Link::up && l->second.rtt_ms >= 0)
        s += " \u00B7 " + std::to_string(l->second.rtt_ms) + " ms";   // a slow link says so
    if (!se.place.empty()) s += " \u00B7 kept there";
    return s;
}

const SshModel::PlaceLink* place_down(const Model& m, const Session& se) {
    if (se.place.empty()) return nullptr;
    const auto it = m.ssh.places.find(se.place);
    // not heard of yet (the watch is starting): as it was when the tab opened, up
    if (it == m.ssh.places.end() || it->second.now.state == kept::PlaceNow::State::up) return nullptr;
    return &it->second;
}

int trip_of(const Model& m, const Session& se) {
    if (!se.place.empty()) {
        const auto p = m.ssh.places.find(se.place);
        return p == m.ssh.places.end() ? 0 : static_cast<int>(p->second.now.rtt_ms);
    }
    if (!se.remote) return 0;
    const auto l = m.ssh.manager.links.find(se.remote->alias);
    return l == m.ssh.manager.links.end() ? 0 : std::max(l->second.rtt_ms, 0);
}

std::optional<ahead::Over> typed_ahead(const Model& m, const Session& se) {
    if (!se.term || (!se.remote && se.place.empty()) || se.link.dropped || place_down(m, se) != nullptr || taken_elsewhere(m, se)) return std::nullopt;
    return se.ahead.over(*se.term, m.wall_ms, trip_of(m, se));
}

Term::Cursor cursor_of(const Model& m, const Session& se) {
    Term::Cursor c = se.term->cursor();
    if (const auto o = typed_ahead(m, se); o && !o->drawn) c.col = o->cursor();
    return c;
}

bool taken_elsewhere(const Model& m, const Session& se) {
    if (se.lent) return true;
    if (se.place.empty() || se.kept_tab == 0) return false;
    const auto it = m.ssh.places.find(se.place);
    return it != m.ssh.places.end() && it->second.now.address == se.kept_address &&
           std::ranges::find(it->second.now.elsewhere, se.kept_tab) != it->second.now.elsewhere.end();
}

std::string shown_where(const Model& m, const Session& se) {
    // (asked for with no name at all: a window of this computer has it)
    if (se.lent) return !se.lent_to.empty() ? "on " + se.lent_to : se.lent_far ? std::string{"on another computer"} : std::string{"in another window"};
    if (const auto it = m.ssh.places.find(se.place); it != m.ssh.places.end())
        for (const kept::PlaceNow::Open& t : it->second.now.open)
            if (t.tab == se.kept_tab) return t.by.empty() ? std::string{"in a window there"} : "on " + t.by;
    return "on another computer";
}

std::vector<kept::PlaceNow::Open> open_there(const Model& m, const std::string& place) {
    const auto it = m.ssh.places.find(place);
    if (it == m.ssh.places.end() || it->second.now.state != kept::PlaceNow::State::up) return {};
    std::vector<kept::PlaceNow::Open> out = it->second.now.open;
    const std::string& at = it->second.now.address;
    m.each_session([&](const Session& se) {   // here already (or on its way): not to be brought
        std::erase_if(out, [&](const kept::PlaceNow::Open& t) {
            return (se.kept_tab == t.tab && se.kept_address == at) || (se.launch && se.launch->adopt == t.tab && se.launch->keep_address == at);
        });
    });
    return out;
}

std::string open_name(const kept::PlaceNow::Open& t) {
    std::string s = !t.title.empty() ? t.title : !t.program.empty() ? t.program : t.cwd.substr(t.cwd.find_last_of('/') + 1);
    if (s.empty()) s = "shell";
    return cut_text(std::move(s), 32);
}

void offer_open(Model& m) {
    constexpr double kFresh = 15.0;   // the listing follows the connection; a tab opened there an hour later is no news here
    for (const auto& [place, at] : m.ssh.connected) {
        if (link_clock(m) - at > kFresh || m.ssh.open_offered.contains(place)) continue;
        const auto open = open_there(m, place);
        if (open.empty()) continue;
        m.ssh.open_offered.insert(place);
        m.ssh.open_offer = place;
        std::string names;
        for (std::size_t i = 0; i < open.size() && i < 3; ++i) names += (i > 0 ? ", " : "") + open_name(open[i]);
        if (open.size() > 3) names += " and " + std::to_string(open.size() - 3) + " more";
        m.toast.card = Toast{.title = (open.size() == 1 ? std::string{"a tab is"} : std::to_string(open.size()) + " tabs are") + " open on " + place,
                             .body = chord(m, "ctrl+shift+r", "\u2303\u21e7R") + " brings " + (open.size() == 1 ? "it" : "them") + " here \u00B7 " + names,
                             .kind = Toast::Kind::info, .action = "bring here"};
        ++m.toast.serial;
        return;
    }
}

std::vector<std::pair<std::string, kept::PlaceNow::Open>> out_there(const Model& m) {
    std::vector<std::pair<std::string, kept::PlaceNow::Open>> out;
    for (const auto& [address, tabs] : m.ssh.out)
        for (const kept::PlaceNow::Open& t : tabs) {
            bool here = false;   // a pane of this window's has it (with its card), or is taking it
            m.each_session([&](const Session& se) {
                here = here || (se.kept_tab == t.tab && se.kept_address == address) ||
                       (se.launch && se.launch->adopt == t.tab && se.launch->keep_address == address);
            });
            if (!here) out.emplace_back(address, t);
        }
    return out;
}

bool lent_free(const Model& m, const Session& se) {
    if (!se.lent || !se.lent_seen) return false;
    const auto it = m.ssh.out.find(se.kept_address);
    return it == m.ssh.out.end() ||
           std::ranges::none_of(it->second, [&](const kept::PlaceNow::Open& t) { return t.tab == se.kept_tab; });
}

void come_home(Model& m) {
    if (m.cfg.demo) return;
    m.each_session([&](Session& se) {
        if (!lent_free(m, se)) return;
        se.lent = se.lent_seen = false;
        se.mirror.reset();
        // (attached as a card's enter would: its screen comes whole from the keeper)
        adopt_kept(m, se, msg::KeptTab{.id = se.kept_tab, .place = se.place, .address = se.kept_address}, Launch{.keep = true, .ask = true});
    });
}

const kept::Question* asking(const Model& m) { return m.ssh.questions.empty() ? nullptr : &m.ssh.questions.front(); }
bool takes_answer(const Model& m) { return asking(m) != nullptr && !m.dialog.ask; }

std::vector<SshHost> host_rows(const Model& m) {
    std::vector<SshHost> out;
    out.reserve(m.ssh.book.hosts.size());
    for (const auto& h0 : m.ssh.book.hosts) {
        const Host h = effective_host(h0, m.ssh.book);   // what connecting uses (folder defaults filled in)
        SshHost s;
        s.alias = h.alias; s.user = h.user; s.hostname = h.hostname; s.port = h.port;
        s.jump = h.jump; s.identity = h.identity;
        s.folder = h.folder;
        s.inherited = h.inherited;
        s.env = static_cast<SshHost::Env>(h.env);   // same order: none, dev, staging, prod
        s.tags = h.tags; s.pinned = h.pinned; s.uses = h.uses; s.last_used = h.last;
        s.source = h.source == HostSource::known ? "known" : h.source == HostSource::history ? "typed" : "";
        s.forwards = h.forwards;
        s.command = h.command;
        s.editable = h.editable();
        m.each_session([&](const Session& se) {   // every tab and pane on it, live
            const auto& r = se.remote;
            if (!r || se.link.dropped) return;
            if (r->alias == h.alias || (r->hostname == h.hostname && r->port == h.port && (r->user.empty() || h.user.empty() || r->user == h.user)))
                ++s.sessions;
        });
        s.connected = s.sessions > 0;
        if (const auto p = m.ssh.places.find(h.alias); p != m.ssh.places.end()) {   // tabs its own keeper keeps
            s.kept = static_cast<int>(p->second.now.tabs);
            s.kept_down = p->second.now.state != kept::PlaceNow::State::up;
        }
        // its tabs one by one: this window's, the ones put away, the ones a window there shows
        m.each_session([&](const Session& se) {
            if (se.place != h.alias || se.kept_tab == 0) return;
            using W = SshHost::Tab::Where;
            const bool taken = taken_elsewhere(m, se);
            const std::string where = taken ? shown_where(m, se) : std::string{};
            s.tabs.push_back({.id = se.kept_tab, .name = !se.name.empty() ? se.name : !se.title.empty() ? se.title : fg_process(se),
                              .folder = se.term ? se.term->cwd() : std::string{},
                              .where = !taken ? W::here : where == "in a window there" ? W::open_there : W::elsewhere,
                              .by = where.starts_with("on ") && where != "on another computer" ? where.substr(3) : std::string{}});
        });
        for (const auto& a : m.away)
            if (a.place == h.alias) s.tabs.push_back({.id = a.id, .name = a.title, .folder = {}, .where = SshHost::Tab::Where::away, .by = {}});
        for (const auto& t : open_there(m, h.alias))
            s.tabs.push_back({.id = t.tab, .name = open_name(t), .folder = t.cwd,
                              .where = t.by.empty() ? SshHost::Tab::Where::open_there : SshHost::Tab::Where::elsewhere, .by = t.by});
        // a window there shows them and its keeper cannot be asked (an older hand): said, not offered
        if (const auto p = m.ssh.places.find(h.alias); p != m.ssh.places.end() && p->second.now.state == kept::PlaceNow::State::up)
            s.kept_stuck = static_cast<int>(std::ranges::count_if(p->second.now.elsewhere, [&](std::uint64_t id) {
                return std::ranges::none_of(s.tabs, [&](const SshHost::Tab& t) { return t.id == id; }) &&
                       std::ranges::none_of(p->second.now.open, [&](const kept::PlaceNow::Open& o) { return o.tab == id; });   // (one on its way here is no row)
            }));
        if (const auto it = m.ssh.manager.links.find(h.alias); it != m.ssh.manager.links.end()) {
            s.link = it->second.state;
            s.rtt_ms = it->second.rtt_ms;
            s.link_error = it->second.error;
        }
        // each tunnel, live: who listens on its local port right now
        for (const auto& fw : h.forwards) {
            const auto f = ssh_forward_parse(fw);
            using T = SshHost::Tunnel;
            T st = T::idle;
            std::string note;
            if (!f) { s.tunnel.push_back(T::idle); s.tunnel_note.emplace_back(); continue; }
            if (f->kind == SshForward::Kind::remote) {
                st = s.connected ? T::remote : T::idle;
                note = s.connected ? "listening on the server's port " + std::to_string(f->listen) : "";
            } else if (m.ssh.manager.ports_known) {
                std::string owner;
                bool listening = false;
                for (std::size_t k = 0; k < m.ssh.manager.ports.size(); ++k)
                    if (m.ssh.manager.ports[k] == f->listen) { listening = true; if (owner.empty()) owner = m.ssh.manager.port_owners[k]; }
                const bool ssh_owns = owner.empty() || owner.find("ssh") != std::string::npos;
                if (listening && !ssh_owns) { st = T::conflict; note = "port " + std::to_string(f->listen) + " is in use by " + owner; }
                else if (s.connected) { st = listening ? T::up : T::down; note = listening ? "ssh is listening on " + std::to_string(f->listen)
                                                                              : "connected, but nothing listens on " + std::to_string(f->listen) + " (in use when ssh started?)"; }
                else if (listening) { st = T::up; note = "another ssh holds port " + std::to_string(f->listen); }
            }
            s.tunnel.push_back(st);
            s.tunnel_note.push_back(std::move(note));
        }
        out.push_back(std::move(s));
    }
    return out;
}

void start_ssh(Model& m, Session& se, const Host& h0, const std::string& cwd) {
    se.link.connected_at = link_clock(m);
    se.link.dropped = false;
    se.link.answered = false;
    if (m.cfg.demo) return;
    Host h = h0;
    const bool keep = m.cfg.tabs_keep && m.env.keeper;
    // ssh.keep_there: the shell runs in that machine's keeper -- reached by
    // this one's, over ssh -- so closing hand, a reboot here or a dead
    // network costs nothing there. A host with its own command or tunnels is
    // plain ssh (they are this machine's to run); one without hand, too.
    std::string place;
    if (keep && m.cfg.ssh_keep_there && h.command.empty() && h.forwards.empty() && !m.ssh.not_there.contains(h.alias))
        place = h.alias;
    // a folder there: cd into it, then the login shell (any login shell reads
    // this: sh's own words, the folder one quoted word)
    if (!cwd.empty() && h.command.empty())
        h.command = "exec sh -c 'cd \"$1\" 2>/dev/null; exec \"${SHELL:-sh}\" -l' sh " + remote::sh_quote(cwd);
    // the drain after this step runs it (fx::spawn builds ssh's argv); in the
    // keeper like any tab (tabs.keep): the connection outlives the window
    se.launch = Launch{.spec = {.cols = m.metrics.fit_cols, .rows = m.metrics.fit_rows, .cwd = place.empty() ? std::string{} : cwd},
                       .ssh = SshTarget{h, m.ssh.book, {.multiplex = m.cfg.ssh_multiplex, .keepalive = m.cfg.ssh_keepalive}},
                       .keep = keep, .keep_address = m.env.keep_address, .place = place,
                       // a password or a new host key: asked in this window (the watch
                       // runs while the tab is being reached, subscribe.cpp)
                       .asks = !place.empty()};
}

}  // namespace detail

App::Session App::spawn_ssh(Model& m, const Host& h, const std::string& cwd) {
    Session se;
    se.sid = m.session_ids.next();
    se.opened_at = m.time;
    se.term = std::make_shared<Term>(std::max(m.metrics.fit_cols, 2), std::max(m.metrics.fit_rows, 1), m.palette,
                                     static_cast<int>(m.cfg.scrollback), m.env.entropy ^ se.sid.get());
    se.term->set_bold_is_bright(m.cfg.bold_is_bright);
    se.term->set_cell_pixels(static_cast<int>(std::lround(m.metrics.cell_w * m.dpi)), static_cast<int>(std::lround(m.metrics.cell_h * m.dpi)));
    se.link.launched = true;
    se.remote = h;
    // what is about to happen, dimmed, so a slow handshake is not a blank screen
    (void)se.term->feed("\x1b[2m\u21C4 " + ssh_command(h) + (cwd.empty() ? "" : "  \u00B7  " + cwd) + "\x1b[0m\r\n");
    start_ssh(m, se, h, cwd);
    return se;
}

App::Session App::spawn_like(Model& m, const Session& from) {
    if (from.remote && m.cfg.ssh_follow && !from.link.dropped) {
        // another shell on that machine, where this one is; the book's entry
        // when it has one (its forwards, its command)
        const Host* b = m.ssh.book.find(from.remote->alias);
        Host h = b ? *b : *from.remote;
        h.command.clear();   // its "on connect" (tmux attach) is for the first tab, not every pane
        h.forwards.clear();  // ...and its tunnels are up already
        return spawn_ssh(m, h, remote_cwd(m, from));
    }
    return spawn_session(m, cwd_of(m, from));
}

// ── the hosts page ───────────────────────────────────────────────────────────

namespace {

std::optional<std::size_t> hosts_tab(const Model& m) {
    for (std::size_t i = 0; i < m.tab_count(); ++i) if (m.at(i).hosts) return i;
    return std::nullopt;
}

/// The selected host's link, probed once per selection: picking a host (the
/// keyboard, a click, opening the page on it) shows whether it answers and in
/// how many ms -- and brings its shared connection up, so Connect after that
/// is instant. Only the host you look at, never the whole book: a page must
/// not ssh to forty machines because you opened it.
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

/// A tab lent to a window on another computer (Session::lent): attached here
/// again, that window asked to let go.
App::Cmd have_back(Model& m, Session& se) {
    if (m.cfg.demo) return {};
    se.lent = se.lent_seen = false;
    se.mirror.reset();
    adopt_kept(m, se, msg::KeptTab{.id = se.kept_tab, .place = se.place, .address = se.kept_address},
               Launch{.keep = true, .ask = true});
    return {};   // the drain starts it
}

/// `n` tabs just put after the one in front: the first of them in front.
App::Cmd front_new(Model& m, std::size_t n) {
    if (n == 0) return {};
    m.strip.switch_dir = 1;
    activate(m, m.active() + 1);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    m.ssh.manager.open = m.tab().hosts;
    App::fit(m);
    return SetTitle{m.tab().title};
}

void say(Model& m, std::string title, std::string body, Toast::Kind kind) {
    m.toast.card = Toast{.title = std::move(title), .body = std::move(body), .kind = kind};
    ++m.toast.serial;
}

}  // namespace

/// ctrl+shift+h: the hosts page -- opened beside you, brought to the front if
/// it is open elsewhere, closed when you are on it. Like the settings.
App::Cmd App::update(Model& m, ToggleHosts) {
    if (m.dialog.ask.has_value()) return {};
    auto& mg = m.ssh.manager;
    if (const auto at = hosts_tab(m)) {
        if (*at == m.active()) return update(m, CloseTab{TabIndex{*at}, Confirm::given});   // on it: done
        mg.from = m.tab().sid;
        m.strip.switch_dir = *at > m.active() ? 1 : -1;
        activate(m, *at);
        m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
        fit(m);
        mg.probed.clear();
        return Cmd::batch(SetTitle{"Hosts"}, update(m, TunnelProbe{}), probe_selected(m));
    }
    mg.from = m.tab().sid;
    // the files may have changed since the last look: read them again, with
    // PuTTY's and MobaXterm's sessions to import; they land a moment later
    m.ssh.sources = host_sources(m);
    mg.ui.import_open = mg.ui.close = mg.ui.filtering = mg.ui.editing = mg.ui.confirm_delete = false;
    mg.ui.tab = 0;
    mg.ui.out.clear();
    mg.ui.filter.clear();
    // start on the host the tab you came from talks to, else the best-ranked one
    mg.ui.sel = -1;
    if (const auto& r = m.tab().remote)
        for (std::size_t i = 0; i < m.ssh.book.hosts.size(); ++i)
            if (m.ssh.book.hosts[i].alias == r->alias) mg.ui.sel = static_cast<int>(i);
    if (mg.ui.sel < 0) {
        const auto r = rank_hosts(host_rows(m), "", unix_now(m));
        mg.ui.sel = r.empty() ? 0 : r.front();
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
    fit(m);
    Cmd load = m.cfg.demo ? Cmd{} : Cmd::run(fx::load_hosts, m.ssh.sources, true);
    mg.probed.clear();   // each opening asks afresh
    return Cmd::batch(std::move(load), SetTitle{"Hosts"}, update(m, TunnelProbe{}), probe_selected(m));
}

App::Cmd App::update(Model& m, Manager p) {
    using A = SshManagerAction;
    p.op(m.ssh.manager.ui);
    std::vector<Cmd> cmds;
    for (auto& a : std::exchange(m.ssh.manager.ui.out, {})) {
        const bool known = a.host >= 0 && a.host < static_cast<int>(m.ssh.book.hosts.size());
        const auto host = [&]() -> const Host& { return m.ssh.book.hosts[static_cast<std::size_t>(a.host)]; };
        switch (a.kind) {
            case A::Kind::connect:
            case A::Kind::connect_here:
            case A::Kind::connect_split:
                if (!known) break;
                cmds.push_back(update(m, ConnectHost{host(), a.kind == A::Kind::connect_here ? Where::this_tab
                                                             : a.kind == A::Kind::connect_split ? Where::split : Where::new_tab}));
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
                const std::string cmd = ssh_command(host());
                say(m, "copied", cmd, Toast::Kind::info);
                cmds.push_back(WriteClipboard{cmd});
                break;
            }
            case A::Kind::save: {
                // the draft back into a Host: a new one is hand's own; an
                // existing one keeps where it came from
                const SshHost& d = a.draft;
                Host h = known ? host() : Host{};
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
                // the open tabs on it follow: a prod mark set now shows now
                m.each_session([&](Session& se) {
                    if (se.remote && se.remote->alias == (a.old_alias.empty() ? h.alias : a.old_alias)) se.remote = h;
                });
                say(m, known ? "saved" : "host added", h.alias, Toast::Kind::success);
                break;
            }
            case A::Kind::remove: {
                if (!known) break;
                const Host h = host();
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::remove_host, m.ssh.sources, h.alias));
                if (h.editable()) {
                    m.ssh.book.hosts.erase(m.ssh.book.hosts.begin() + a.host);
                    m.ssh.manager.ui.sel = std::min(m.ssh.manager.ui.sel, static_cast<int>(m.ssh.book.hosts.size()) - 1);
                } else {   // a ~/.ssh/config host stays; only hand's notes on it go
                    Host& x = m.ssh.book.hosts[static_cast<std::size_t>(a.host)];
                    x.pinned = false; x.tags.clear(); x.forwards.clear(); x.command.clear();
                    x.env_set = false; x.env = guess_env(x.alias, x.hostname);
                }
                say(m, h.editable() ? "host deleted" : "notes forgotten", h.alias, Toast::Kind::info);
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
                say(m, "folder saved", f.name, Toast::Kind::success);
                break;
            }
            case A::Kind::remove_folder:
                if (!m.cfg.demo) cmds.push_back(Cmd::run(fx::remove_folder, m.ssh.sources, a.old_alias));
                std::erase_if(m.ssh.book.folders, [&](const Folder& x) { return x.name == a.old_alias; });
                say(m, "folder settings removed", a.old_alias + ": its hosts keep their own", Toast::Kind::info);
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
                say(m, added ? "imported" : "nothing new",
                    added ? std::to_string(added) + (added == 1 ? " host" : " hosts") + " from " + src.name + ", in folder " + src.name
                          : "every " + src.name + " session is here already",
                    added ? Toast::Kind::success : Toast::Kind::info);
                break;
            }
            case A::Kind::open_url:
                cmds.push_back(update(m, OpenUrl{a.path}));
                break;
            case A::Kind::tab_show: {   // one of this window's: to the front, its pane focused
                if (!known) break;
                std::optional<std::pair<std::size_t, SessionId>> at;
                for (std::size_t i = 0; i < m.tab_count() && !at; ++i) {
                    if (m.at(i).place == host().alias && m.at(i).kept_tab == a.tab) at = std::pair{i, m.at(i).sid};
                    for (const Session& pane : m.at(i).panes)
                        if (pane.place == host().alias && pane.kept_tab == a.tab) at = std::pair{i, pane.sid};
                }
                if (!at) break;
                m.strip.switch_dir = at->first > m.active() ? 1 : -1;
                activate(m, at->first);
                focus_in_tab(m, at->first, at->second);
                m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
                m.ssh.manager.open = m.tab().hosts;
                fit(m);
                cmds.push_back(SetTitle{m.tab().title});
                break;
            }
            case A::Kind::tab_bring:
                if (known) cmds.push_back(update(m, BringOpen{host().alias, a.tab}));
                break;
            case A::Kind::files_open: case A::Kind::files_get: case A::Kind::files_put: case A::Kind::files_mkdir:
            case A::Kind::files_terminal: case A::Kind::files_copy_path:
                break;   // no Files tab here (props.files off): a host's files are a terminal's there
        }
    }
    cmds.push_back(probe_selected(m));
    if (std::exchange(m.ssh.manager.ui.close, false))   // esc on the list: done with the page
        if (const auto at = hosts_tab(m)) cmds.push_back(update(m, CloseTab{TabIndex{*at}, Confirm::given}));
    return Cmd::batch(std::move(cmds));
}

// ── connecting ───────────────────────────────────────────────────────────────

App::Cmd App::update(Model& m, ConnectHost c) {
    Cmd used = m.cfg.demo ? Cmd{} : Cmd::run(fx::record_use, m.ssh.sources, c.host, unix_now(m));
    for (auto& x : m.ssh.book.hosts)
        if (x.alias == c.host.alias) { ++x.uses; x.last = unix_now(m); }
    // from the hosts page, "here" and "beside" mean the tab you opened it from
    if (m.tab().hosts && c.where != Where::new_tab) {
        const auto t = m.tab_of(m.ssh.manager.from);
        if (!t || m.at(*t).page()) c.where = Where::new_tab;   // gone meanwhile: a tab of its own
        else {
            m.strip.switch_dir = *t > m.active() ? 1 : -1;
            activate(m, *t);
            focus_in_tab(m, *t, m.ssh.manager.from);
            m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
            fit(m);
        }
    }
    if (c.where == Where::this_tab) {
        // typed at the prompt (scrollback and cwd stay); only into a quiet
        // local shell -- never into a running program, nor down another ssh
        Session& se = m.tab();
        if (se.pty && !se.page() && !se.link.launched && !se.remote && busy_of(m, se, nullptr).empty()) {
            se.input += se.term->encode_paste(ssh_command(c.host)) + "\r";
            return Cmd::batch(std::move(used), SetTitle{c.host.alias});
        }
        c.where = Where::new_tab;
    }
    if (c.where == Where::split && !m.tab().page()) {
        const Dir side = auto_side(m, m.tab().sid);
        const std::size_t before = m.tab().panes.size();
        Cmd split = split_with(m, spawn_ssh(m, c.host, c.cwd), side == Dir::left || side == Dir::right);
        if (m.tab().panes.size() > before) return Cmd::batch(std::move(used), std::move(split), SetTitle{c.host.alias});
        // no room for two: a tab of its own
    }
    const bool first_split = m.tab_count() == 1 && !m.cfg.strip_always();
    // beside the current tab, not at the end: it belongs to what you were doing
    const std::size_t at = m.tabs.insert(m.active() + 1, spawn_ssh(m, c.host, c.cwd));
    if (m.at(at).launch && !m.at(at).launch->place.empty()) m.at(at).launch->resume = true;   // its kept tabs first, if it has some
    m.strip.switch_dir = 1;
    activate(m, at);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    if (first_split && !m.cfg.motion) m.strip.t = 1.0f;
    fit(m);
    return Cmd::batch(std::move(used), SetTitle{c.host.alias});
}

App::Cmd App::update(Model& m, Reconnect r) {
    Session* se = r.sid == kNoSession ? &m.tab() : m.session(r.sid);
    if (se == nullptr || !se->link.dropped || !se->remote) return {};
    if (r.sid == kNoSession) se->link.attempts = 0;   // asked for now: the schedule starts over
    se->link.retry_at = -1.0;
    (void)se->term->feed("\r\n\x1b[2m\u21C4 reconnecting to " + se->remote->alias + "\u2026\x1b[0m\r\n");
    // a live terminal at once: a host that asks for a password (or a 2FA
    // code) on the way back in gets its keys. A try that fails within
    // seconds comes back as Exited 255 and backs off (session.cpp). The
    // same sid: a pane keeps its place in its tab's layout.
    start_ssh(m, *se, *se->remote, remote_cwd(m, *se));
    se->grid_key = 0;
    if (se == &m.tab()) settle_scroll(m);
    return {};
}

App::Cmd App::update(Model& m, RetryTick) {
    std::vector<SessionId> due;
    m.each_session([&](const Session& se) {
        if (se.link.dropped && se.link.retry_at >= 0.0 && link_clock(m) >= se.link.retry_at && !se.pty && !se.launch && !se.starting)
            due.push_back(se.sid);
    });
    std::vector<Cmd> cmds;
    for (const SessionId sid : due) cmds.push_back(update(m, Reconnect{sid}));
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, HostsLoaded h) {
    m.ssh.book = std::move(h.book);
    if (h.imports) m.ssh.manager.imports = std::move(*h.imports);
    // keep the page on a sane row of the new book
    const int n = static_cast<int>(m.ssh.book.hosts.size());
    m.ssh.manager.ui.sel = std::clamp(m.ssh.manager.ui.sel, 0, std::max(n - 1, 0));
    // tabs already on a host the book knows take its notes (a prod mark)
    m.each_session([&](Session& se) {
        if (se.remote) {
            if (const Host* b = m.ssh.book.find(se.remote->alias)) se.remote = *b;
        } else if (!se.place.empty()) {   // a tab kept on a host, back from before the book was read
            if (const Host* b = m.ssh.book.find(se.place)) se.remote = *b;
        }
    });
    return probe_selected(m);
}

App::Cmd App::update(Model& m, TunnelProbe) {
    if (!m.ssh.manager.open || m.cfg.demo) return {};
    return Cmd::task(TaskKey{"ssh.ports"}, fx::tunnel_scan);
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

/// The connected ssh tab in front: one round trip over its shared connection
/// (no new login: an exec of `true`), shown on its tab.
App::Cmd App::update(Model& m, TabLinkProbe) {
    const Session& se = m.tab();
    if (m.cfg.demo || !se.remote || !se.link.launched || se.link.dropped || !se.link.answered) return {};
    const Host* b = m.ssh.book.find(se.remote->alias);
    return Cmd::task(TaskKey{"ssh.tabprobe"}, fx::probe_link, b ? *b : *se.remote, m.ssh.book);
}

/// The keepers' word on their places. A tab kept on a place whose link went
/// down shows it (its card, its second line); one that comes back, too.
App::Cmd App::update(Model& m, PlaceNews n) {
    const KeepSelected hold{m};
    using S = kept::PlaceNow::State;
    const double now = link_clock(m);
    std::map<std::string, SshModel::PlaceLink> next;
    std::vector<std::string> dropped, back;
    // tabs of this window that a window on another machine takes now
    std::vector<SessionId> was_taken;
    m.each_session([&](const Session& se) {
        if (taken_elsewhere(m, se)) was_taken.push_back(se.sid);
    });
    for (kept::PlaceNow& p : n.list) {
        const auto was = m.ssh.places.find(p.name);
        const bool had = was != m.ssh.places.end();
        // THP took: keys typed as the link died that never got there -- said,
        // never typed late (a late `rm` is worse than a lost one)
        if (had && p.lost > was->second.now.lost && p.address == was->second.now.address) {
            const std::uint32_t k = p.lost - was->second.now.lost;
            say(m, "\u21C4 " + p.name + " missed what you typed",
                std::to_string(k) + (k == 1 ? " key" : " keys") + " typed as the link dropped never arrived \u00B7 type again if needed",
                Toast::Kind::warning);
        }
        // a tab asked for there that the window showing it kept: why, in that machine's words
        if (had && p.refusals > was->second.now.refusals && p.address == was->second.now.address && !p.refused.empty()) {
            std::string name;
            m.each_session([&](const Session& se) {
                if (se.kept_tab == p.refused_tab && se.kept_address == p.address && se.place == p.name)
                    name = !se.name.empty() ? se.name : !se.title.empty() ? se.title : std::string{};
            });
            say(m, (name.empty() ? std::string{"the tab"} : name) + " stays on " + p.name, p.refused, Toast::Kind::warning);
        }
        SshModel::PlaceLink l;
        if (p.state != S::up) l.down_at = had && was->second.down_at >= 0.0 ? was->second.down_at : now;
        // the keeper says when only as it changes: the same word keeps its deadline
        if (p.state == S::retrying && p.retry_in_ms >= 0)
            l.retry_at = had && was->second.now == p ? was->second.retry_at : now + p.retry_in_ms / 1000.0;
        if (had && was->second.now.state == S::up && p.state != S::up) dropped.push_back(p.name);
        if (had && was->second.now.state != S::up && p.state == S::up) back.push_back(p.name);
        l.now = std::move(p);
        const std::string name = l.now.name;
        next[name] = std::move(l);
    }
    m.ssh.places = std::move(next);
    // a tab of this window there, not in front: a word in the corner
    const auto tabs_at = [&](const std::string& place) {
        int k = 0;
        m.each_session([&](const Session& se) { k += se.place == place ? 1 : 0; });
        return k;
    };
    for (const std::string& p : dropped)
        if (const int k = tabs_at(p); k > 0 && m.tab().place != p)
            say(m, "\u21C4 lost " + p, (k == 1 ? "its tab is" : std::to_string(k) + " tabs are") + std::string{" still running there \u00B7 reconnecting by itself"},
                Toast::Kind::warning);
    for (const std::string& p : back)
        if (const int k = tabs_at(p); k > 0)
            say(m, "\u21C4 " + p + " is back", k == 1 ? "its tab carried on where it was" : std::to_string(k) + " tabs carried on where they were",
                Toast::Kind::success);
    // ...and one a window on another computer took (the latest word: said last)
    int taken = 0;
    std::string taken_place;
    m.each_session([&](const Session& se) {
        if (taken_elsewhere(m, se) && se.sid != m.tab().sid && std::ranges::find(was_taken, se.sid) == was_taken.end()) {
            ++taken;
            taken_place = se.place;
        }
    });
    if (taken > 0)
        say(m, (taken == 1 ? "a tab on " + taken_place + " is" : std::to_string(taken) + " tabs on " + taken_place + " are") +
                   std::string{" open on another computer"},
            "this window stopped following it \u00B7 enter in it takes it back", Toast::Kind::info);
    offer_open(m);
    return gather_tabs(m);
}

App::Cmd App::update(Model& m, RetryPlace r) {
    const std::string place = r.place.empty() ? m.tab().place : r.place;
    const auto it = m.ssh.places.find(place);
    if (place.empty() || it == m.ssh.places.end() || it->second.now.state == kept::PlaceNow::State::up) return {};
    // what the keeper will say next anyway: it is trying
    it->second.now.state = kept::PlaceNow::State::connecting;
    it->second.retry_at = -1.0;
    if (m.cfg.demo) return {};
    return Cmd::task(TaskKey{"place.retry"}, fx::retry_place, m.env.keep_address, place);
}

App::Cmd App::update(Model& m, TakeBack t) {
    come_home(m);   // you are here: the ones nobody shows any more need no asking
    std::vector<SessionId> panes;
    m.each_session([&](const Session& s) {
        if (s.sid != t.sid && taken_elsewhere(m, s)) panes.push_back(s.sid);
    });
    if (t.sid == kNoSession) {   // every one of them
        if (m.toast.card && m.toast.card->action == "take them back") m.toast.card.reset();
        std::vector<Cmd> cmds;
        for (const SessionId sid : panes) {
            Session* s = m.session(sid);
            if (s->lent) {
                cmds.push_back(have_back(m, *s));
            } else {
                std::erase(m.ssh.places[s->place].now.elsewhere, s->kept_tab);
                if (!m.cfg.demo) cmds.push_back(Cmd::task(fx::take_back, s->kept_address, s->kept_tab));
            }
        }
        cmds.push_back(update(m, TakeHome{}));   // ...and those this window has no pane for
        return Cmd::batch(std::move(cmds));
    }
    Session* se = m.session(t.sid);
    if (se == nullptr || !taken_elsewhere(m, *se)) return {};
    if (const std::size_t n = panes.size() + out_there(m).size(); n > 0) {   // you are back at this computer: the rest, in one go
        m.toast.card = Toast{.title = (n == 1 ? std::string{"1 more tab is"} : std::to_string(n) + " more tabs are") + " on another computer",
                             .body = chord(m, "ctrl+shift+r", "\u2303\u21e7R") + " takes " + (n == 1 ? "it" : "them") + " back too",
                             .kind = Toast::Kind::info, .action = "take them back"};
        ++m.toast.serial;
    }
    if (se->lent) {
        Cmd back = have_back(m, *se);
        if (!se->lent) se->input += t.type;   // (it waits for the tab: asked for and not had, it goes nowhere)
        return back;
    }
    // what the keeper will say next anyway: it follows the tab here again
    std::erase(m.ssh.places[se->place].now.elsewhere, se->kept_tab);
    se->mirror.reset();
    se->input += t.type;   // (a key into a tab at a place takes it back there too, key included)
    if (m.cfg.demo) return {};
    return Cmd::task(fx::take_back, se->kept_address, se->kept_tab);
}

/// The keeper asks for a tab of this window's, for one on another computer:
/// the screen as it is goes to the keeper, then the pty. The pane stays, with
/// a card that takes the tab back.
App::Cmd App::update(Model& m, TabWanted w) {
    Session* se = nullptr;
    m.each_session([&](Session& s) {
        if (s.pty && s.kept && s.kept_tab == w.tab && s.kept_address == w.address) se = &s;
    });
    if (se == nullptr) return {};   // another window's, or let go already
    std::vector<Cmd> cmds;
    if (se->term)
        cmds.push_back(Cmd::run(fx::pty_checkpoint, se->pty.share(), se->kept_at(), se->term->pack()));
    cmds.push_back(Cmd::run(fx::pty_let_go, std::exchange(se->pty, PtyRef{}).share()));
    se->lent = true;
    se->lent_seen = false;
    se->mirror.reset();
    se->lent_to = w.by == "another computer" ? std::string{} : w.by;
    se->lent_far = !w.by.empty();
    se->input.clear();
    se->grid_key = 0;
    // To a window of this same computer (only a keeper elsewhere names
    // itself): the tab MOVED, as a tab dragged between two windows does --
    // a still of it left behind here would be a second place to look for
    // one thing on one desk. The window's last tab stays, with its card: a
    // window is not closed from under you.
    const auto its_tab = m.tab_of(se->sid);
    if (w.by.empty() && (m.tab_count() > 1 || (its_tab && !m.at(*its_tab).panes.empty())) && !m.cfg.demo) {
        const std::string name = !se->name.empty() ? se->name : !se->title.empty() ? se->title : fg_process(*se);
        const SessionId sid = se->sid;
        cmds.push_back(update(m, ClosePane{sid, Confirm::given, true}));   // (its pty is let go: nothing ends)
        say(m, (name.empty() ? std::string{"a tab"} : name) + " moved to another window",
            chord(m, "ctrl+shift+L", "\u2318\u21e7L") + " lists every tab, and where it is", Toast::Kind::info);
        return Cmd::batch(std::move(cmds));
    }
    if (se->sid != m.tab().sid) {
        int n = 0;
        m.each_session([&](const Session& s) { n += s.lent ? 1 : 0; });
        say(m, (n == 1 ? std::string{"a tab is"} : std::to_string(n) + " tabs are") + " open " + shown_where(m, *se) + " now",
            "still running here \u00B7 enter in one takes it back", Toast::Kind::info);
    }
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, TabGone g) {
    SessionId sid = kNoSession;
    m.each_session([&](const Session& s) {
        if (s.lent && s.kept_tab == g.tab && s.kept_address == g.address) sid = s.sid;
    });
    return sid == kNoSession ? Cmd{} : update(m, ClosePane{sid, Confirm::given, true});   // as if it had ended here
}

/// Tabs open at a place, into this window: attaching is asking (the keepers
/// pass it on), and the window there lets go. With them, the place's tabs
/// this window had and does not show: taken by a third computer, put away.
App::Cmd App::update(Model& m, BringOpen b) {
    const auto it = m.ssh.places.find(b.place);
    if (it == m.ssh.places.end()) return {};
    if (m.toast.card && m.toast.card->action == "bring here") m.toast.card.reset();
    if (m.cfg.demo) return {};
    std::vector<Cmd> cmds;
    std::vector<SessionId> taken;
    m.each_session([&](const Session& se) {
        if (se.place == b.place && (b.tab == 0 || se.kept_tab == b.tab) && taken_elsewhere(m, se)) taken.push_back(se.sid);
    });
    for (const SessionId sid : taken) {
        Session* s = m.session(sid);
        std::erase(m.ssh.places[s->place].now.elsewhere, s->kept_tab);
        cmds.push_back(Cmd::task(fx::take_back, s->kept_address, s->kept_tab));
    }
    std::vector<std::uint64_t> away;
    for (const auto& a : m.away)
        if (a.place == b.place && (b.tab == 0 || a.id == b.tab)) away.push_back(a.serial);
    for (const std::uint64_t serial : away) cmds.push_back(update(m, BringBack{serial}));
    std::size_t n = 0;
    for (const kept::PlaceNow::Open& t : open_there(m, b.place)) {
        if (b.tab != 0 && t.tab != b.tab) continue;
        Session se = spawn_session(m, "");
        // what is happening, dimmed: the window there is asked, and lets go within moments (its screen replaces this)
        (void)se.term->feed("\x1b[2m\u21C4 asking " + b.place + " for " + open_name(t) + "\u2026\x1b[0m\r\n");
        adopt_kept(m, se, msg::KeptTab{.id = t.tab, .title = t.title, .cwd = t.cwd, .program = t.program, .place = b.place, .address = it->second.now.address},
                   Launch{.spec = {.cols = m.metrics.fit_cols, .rows = m.metrics.fit_rows}, .keep = true, .keep_address = m.env.keep_address, .ask = true});
        (void)m.tabs.insert(m.active() + 1 + n, std::move(se));
        ++n;
    }
    if (n > 0) cmds.push_back(front_new(m, n));
    else if (taken.size() == 1 && away.empty()) {   // the one asked for is a pane here: to it
        for (std::size_t i = 0; i < m.tab_count(); ++i) {
            const bool in = m.at(i).sid == taken.front() || std::ranges::any_of(m.at(i).panes, [&](const Session& p) { return p.sid == taken.front(); });
            if (!in || i == m.active()) continue;
            m.strip.switch_dir = i > m.active() ? 1 : -1;
            activate(m, i);
            focus_in_tab(m, i, taken.front());
            m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
            m.ssh.manager.open = m.tab().hosts;
            fit(m);
            cmds.push_back(SetTitle{m.tab().title});
            break;
        }
    }
    return Cmd::batch(std::move(cmds));
}

/// The keeper's word on which of this machine's tabs only another computer
/// shows. Those this window has no pane for (it opened after they went) are
/// offered back once, and stay in the menu.
App::Cmd App::update(Model& m, LentNews n) {
    const KeepSelected hold{m};
    if (n.tabs.empty()) m.ssh.out.erase(n.address);
    else m.ssh.out[n.address] = std::move(n.tabs);
    // a pane lent out that the keeper names: once it names it no more, that
    // computer let go (lent_free) -- and the pane carries on when you are here
    m.each_session([&](Session& se) {
        if (!se.lent || se.kept_address != n.address) return;
        const auto it = m.ssh.out.find(n.address);
        if (it != m.ssh.out.end())
            if (const auto t = std::ranges::find_if(it->second, [&](const kept::PlaceNow::Open& o) { return o.tab == se.kept_tab; }); t != it->second.end()) {
                se.lent_seen = true;
                se.lent_far = true;   // (listed as out: only another computer shows it)
                if (!t->by.empty()) se.lent_to = t->by;   // (who has it now: it may have moved on to a third computer)
            }
        se.grid_key = 0;
    });
    const auto out = out_there(m);
    if (out.empty() || m.ssh.out_offered) return {};
    m.ssh.out_offered = true;
    std::string names;
    for (std::size_t i = 0; i < out.size() && i < 3; ++i) names += (i > 0 ? ", " : "") + open_name(out[i].second);
    if (out.size() > 3) names += " and " + std::to_string(out.size() - 3) + " more";
    // one computer has them all: named
    const std::string& by = out.front().second.by;
    const bool one = !by.empty() && std::ranges::all_of(out, [&](const auto& o) { return o.second.by == by; });
    m.toast.card = Toast{.title = (out.size() == 1 ? std::string{"a tab of this computer is"} : std::to_string(out.size()) + " tabs of this computer are") +
                                  " open on " + (one ? by : std::string{"another one"}),
                         .body = chord(m, "ctrl+shift+r", "\u2303\u21e7R") + " takes " + (out.size() == 1 ? "it" : "them") + " back \u00B7 " + names,
                         .kind = Toast::Kind::info, .action = "take them back"};
    ++m.toast.serial;
    return {};
}

/// ...one of them (or all) into this window: asked for, as a card's enter asks.
App::Cmd App::update(Model& m, TakeHome h) {
    if (m.cfg.demo) return {};
    std::size_t n = 0;
    for (const auto& [address, t] : out_there(m)) {
        if (h.tab != 0 && (t.tab != h.tab || address != h.address)) continue;
        Session se = spawn_session(m, "");
        se.kept = true;   // (not had after all: the pane goes, and a word says why)
        se.brought = true;
        se.kept_tab = t.tab;
        se.kept_address = address;
        (void)se.term->feed("\x1b[2m\u21C4 asking " + (t.by.empty() ? std::string{"the other computer"} : t.by) + " for " + open_name(t) + "\u2026\x1b[0m\r\n");
        adopt_kept(m, se, msg::KeptTab{.id = t.tab, .title = t.title, .cwd = t.cwd, .program = t.program, .address = address},
                   Launch{.spec = {.cols = m.metrics.fit_cols, .rows = m.metrics.fit_rows}, .keep = true, .ask = true});
        (void)m.tabs.insert(m.active() + 1 + n, std::move(se));
        ++n;
    }
    return front_new(m, n);
}

App::Cmd App::update(Model& m, InstallHand i) {
    const Host* h = m.ssh.book.find(i.alias);
    if (h == nullptr || m.cfg.demo || !m.ssh.installing.insert(i.alias).second) return {};
    if (m.toast.card && m.toast.card->action == "install on " + i.alias) m.toast.card.reset();
    say(m, "putting hand on " + i.alias + "\u2026", "this machine's hand, to ~/.local/bin there", Toast::Kind::info);
    return Cmd::task(fx::install_hand, effective_host(*h, m.ssh.book), m.ssh.book);
}

App::Cmd App::update(Model& m, HandInstalled d) {
    m.ssh.installing.erase(d.alias);
    if (!d.ok) {
        say(m, "hand did not go on " + d.alias, d.what, Toast::Kind::warning);
        return {};
    }
    // the next tab there is kept there
    m.ssh.not_there.erase(d.alias);
    say(m, d.what.empty() ? "hand is on " + d.alias : d.what + " is on " + d.alias,
        "new tabs there are kept there: they outlive this window, a reboot here and the network", Toast::Kind::success);
    return {};
}

namespace {
/// What was typed for a question, gone: wiped, not only dropped.
void forget_draft(Model& m) {
    std::ranges::fill(m.ssh.draft, '\0');
    m.ssh.draft.clear();
}
/// The question in front is settled: the next one (if any) comes in.
void next_question(Model& m) {
    forget_draft(m);
    m.ssh.questions.erase(m.ssh.questions.begin());
    m.ssh.asked_t = 0.0f;
}
}  // namespace

/// ssh asks (a password, a code, a new host key) on a place's behalf: the
/// window shows it over everything, oldest first, until it is answered here
/// or anywhere else (another window, `hand keep --reach`).
App::Cmd App::update(Model& m, PlaceAsks a) {
    auto& qs = m.ssh.questions;
    const auto same = [&](const kept::Question& q) { return q.address == a.q.address && q.id == a.q.id; };
    if (a.q.done) {
        if (!qs.empty() && same(qs.front())) next_question(m);
        else std::erase_if(qs, same);
        return {};
    }
    constexpr std::size_t kMaxShown = 8;   // the keeper holds more; they come as these go
    if (std::ranges::any_of(qs, same) || qs.size() >= kMaxShown) return {};
    qs.push_back(std::move(a.q));
    if (qs.size() == 1) {
        forget_draft(m);
        m.ssh.asked_t = 0.0f;
    }
    // ssh waits on it: a window in the background says so on the desktop
    if (!m.focused && !m.cfg.demo) {
        const kept::Question& q = qs.back();
        const bool key = q.kind == kept::Question::Kind::confirm;
        return Cmd::run(fx::notify, fx::DesktopNote{.title = q.place + (key ? ": a new host key" : " is asking"),
                                                    .body = key ? "compare its fingerprint in hand" : q.text.substr(0, q.text.find('\n')),
                                                    .urgency = 2});
    }
    return {};
}

App::Cmd App::update(Model& m, QuestionAct a) {
    const kept::Question* q = asking(m);
    if (q == nullptr) return {};
    using D = QuestionAct::Do;
    using K = kept::Question::Kind;
    const bool typed = q->kind == K::secret || q->kind == K::visible;
    constexpr std::size_t kMaxAnswer = 1024;
    switch (a.what) {
        case D::type:
            if (typed && m.ssh.draft.size() + a.text.size() <= kMaxAnswer) m.ssh.draft += a.text;
            std::ranges::fill(a.text, '\0');
            return {};
        case D::erase:   // one character, not one byte
            while (typed && !m.ssh.draft.empty()) {
                const auto c = static_cast<unsigned char>(m.ssh.draft.back());
                m.ssh.draft.back() = '\0';
                m.ssh.draft.pop_back();
                if ((c & 0xC0U) != 0x80U) break;
            }
            return {};
        case D::clear: forget_draft(m); return {};
        case D::answer:
        case D::cancel: break;
    }
    const kept::Question asked = *q;
    const bool cancel = a.what == D::cancel;
    std::string text = cancel ? std::string{} : asked.kind == K::confirm ? std::string{"yes"} : m.ssh.draft;
    next_question(m);
    // a notice has no answer: it goes when ssh is done with it (put away here meanwhile)
    if (asked.kind == K::notice || m.cfg.demo) return {};
    return Cmd::task(fx::answer_question, asked.address, asked.id, std::move(text), cancel);
}

}  // namespace hand

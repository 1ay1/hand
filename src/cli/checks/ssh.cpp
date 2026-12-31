// hand::cli::checks — ssh: ~/.ssh/config, hosts.vibe, the hosts page
// (ctrl+shift+h), ssh tabs, a dropped link, reconnecting, following a host
// into new tabs and panes.

#include "suites.hpp"

#include "../../app/detail.hpp"
#include "../../view/view.hpp"
#include <hand/core/platform.hpp>
#include <hand/ssh/remote.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

namespace {

/// Every text node in the window (and its overlays) that holds `s`.
bool has_text(Runtime& rt, std::string_view s) {
    const std::function<bool(const Node&)> walk = [&](const Node& n) {
        if (n.kind() == NodeKind::text && n.text().find(s) != std::string_view::npos) return true;
        for (const auto& k : n.children()) if (walk(k)) return true;
        return false;
    };
    for (const auto& o : rt.host().overlays().items()) if (walk(o.content)) return true;
    return walk(rt.tree());
}

std::optional<std::size_t> hosts_tab(const hand::App::Model& m) {
    for (std::size_t i = 0; i < m.tab_count(); ++i) if (m.at(i).hosts) return i;
    return std::nullopt;
}

}  // namespace

void ssh([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    rt.window().resize(size);
    using A = hand::App;
    using E = mayag::Edit<A::Model>;
    using K = mayag::Key;
    const Mods cs{.shift = true, .ctrl = true};

    // ── the book: ~/.ssh/config the way ssh reads it, known_hosts, hosts.vibe ──
    const std::string dir = (std::filesystem::temp_directory_path() / ("hand-ssh-" + std::to_string(hand::self_pid()))).string();
    std::filesystem::create_directories(dir + "/conf.d");
    const auto put = [](const std::string& p, const std::string& s) { std::FILE* f = std::fopen(p.c_str(), "w"); std::fputs(s.c_str(), f); std::fclose(f); };
    put(dir + "/config",
        "# test\nHost *.internal\n  User ops\nHost prod-db\n  HostName 10.0.3.4\n  User deploy\n  ProxyJump bastion\n"
        "Host bastion gpu-box !nope\n  HostName %h.example.com\nHost gpu-box\n  Port 2222\n  User root\n"
        "Include " + std::string{dir} + "/conf.d/*\nHost *\n  User fallback\n  IdentityFile ~/.ssh/id_ed25519\n");
    put(dir + "/conf.d/extra", "Host api.staging.internal\n");
    put(dir + "/known", "seen.example.org ssh-ed25519 AAAA\n[odd.example.org]:2200 ssh-rsa AAAA\n|1|hashed= ssh-rsa AAAA\n10.0.3.4 ssh-ed25519 AAAA\n");
    const hand::HostSources src{.ssh_config = dir + "/config", .known_hosts = dir + "/known", .store = dir + "/hosts.vibe"};
    auto book = hand::hosts_load(src);
    const auto* db = book.find("prod-db");
    const auto* gpu = book.find("gpu-box");
    const auto* api = book.find("api.staging.internal");
    ok(db && db->hostname == "10.0.3.4" && db->user == "deploy" && db->jump == "bastion" && db->env == hand::HostEnv::prod,
       "ssh_config: HostName / User / ProxyJump, and prod-db reads as prod");
    ok(gpu && gpu->hostname == "gpu-box.example.com" && gpu->port == 2222 && gpu->user == "root" && !book.find("nope") && !book.find("*.internal"),
       "ssh_config: %h, first-wins across blocks, globs and !negations are not hosts");
    ok(api && api->user == "ops" && api->env == hand::HostEnv::staging, "ssh_config: Include, a glob block applies, staging from the name");
    ok(book.find("seen.example.org") && book.find("odd.example.org:2200") && book.find("odd.example.org:2200")->port == 2200 &&
       !book.find("10.0.3.4"), "known_hosts: new machines listed, [host]:port kept, hashed and known ones skipped");
    const auto d = hand::parse_destination("deploy@10.0.0.9:2201");
    const auto s = hand::ssh_destination({"ssh", "-t", "-p", "2022", "-l", "me", "-o", "Foo=bar", "box.lan", "uptime"});
    ok(d && d->user == "deploy" && d->hostname == "10.0.0.9" && d->port == 2201 && !hand::parse_destination("a b") &&
       s && s->hostname == "box.lan" && s->user == "me" && s->port == 2022, "destinations: typed user@host:port, and a running ssh's argv");
    if (gpu) {
        const auto argv = hand::ssh_argv(*gpu, book, {});
        const auto has = [](const std::vector<std::string>& a, std::string_view w) { return std::find(a.begin(), a.end(), w) != a.end(); };
        auto own = book;   // a config that sets them itself is left alone
        own.sets_qos = own.sets_obscure = true;
        const auto theirs = hand::ssh_argv(*gpu, own, {});
        ok(has(argv, "IPQoS=ef") && !has(theirs, "IPQoS=ef") && !has(theirs, "ObscureKeystrokeTiming=no"),
           "keys go out marked interactive and undelayed, unless ~/.ssh/config says otherwise");
        own.sets_compress = true;
        ok(has(hand::remote::bulk_opts(book), "Compression=yes") && hand::remote::bulk_opts(own).empty(),
           "a keeper's link to a place is compressed (a tab's whole screen comes over it), unless ~/.ssh/config says otherwise");
        const bool muxed = std::find(argv.begin(), argv.end(), "ControlMaster=auto") != argv.end();
        ok(argv.back() == "gpu-box" && muxed == hand::plat::ssh_can_share(),
           "a config host runs as `ssh <alias>`, its connection shared where this OS's ssh can share one");
        hand::hosts_record_use(src, *gpu, 1000);
        hand::hosts_record_use(src, *gpu, 2000);
    }
    if (db) hand::hosts_set_pinned(src, *db, true);
    if (d) hand::hosts_record_use(src, *d, 1500);
    book = hand::hosts_load(src);
    ok(book.find("gpu-box") && book.find("gpu-box")->uses == 2 && book.find("gpu-box")->last == 2000 && book.find("prod-db")->pinned &&
       book.find("deploy@10.0.0.9:2201") && book.find("deploy@10.0.0.9:2201")->port == 2201,
       "hosts.vibe: uses, last, pinned, and a typed host remembered");
    std::filesystem::remove_all(dir);

    // ── the hosts page: a tab like the settings ─────────────────────────────
    // the demo: no real ssh runs, and no host book is read from disk to
    // replace the fixture (a scripted run's tabs have no shell either)
    const bool demo_was = rt.model().cfg.demo;
    rt.send(A::Msg{E{[](A::Model& mm) {
        mm.cfg.demo = true;
        mm.ssh.book = hand::HostBook{};
        for (const char* a : {"prod-db", "gpu-box", "build-01"}) { hand::Host h; h.alias = a; h.hostname = a; mm.ssh.book.hosts.push_back(h); }
        mm.ssh.book.hosts[0].env = hand::HostEnv::prod;
        mm.ssh.book.hosts[0].user = "deploy";
    }}});
    rt.tick();
    const std::size_t tabs0 = rt.model().tab_count();
    const SessionId home = rt.model().tab().sid;
    rt.press_key(K::h, cs);
    rt.tick();
    ok(rt.model().ssh.manager.open && rt.model().tab().hosts && rt.model().tab_count() == tabs0 + 1 &&
           rt.node_rect(dsl::node_id("mgr.connect")).has_value() && rt.host().overlays().items().empty(),
       "ctrl+shift+h opens the hosts as a tab (no overlay), on a host, ready to connect");
    {
        const auto r = rt.node_rect(dsl::node_id("mgr"));
        const auto strip = rt.node_rect(dsl::node_id("tabs"));
        ok(r && strip && std::fabs(r->width() - rt.model().size.x) < 2.0f && !r->intersects(*strip),
           "...filling the content column beside the tab strip, like the settings (no card, no scrim)");
    }
    ok(!rt.node_rect(dsl::part_id("mgr.tab", 1)).has_value(), "...with no Files tab (a host's files are a terminal's there)");
    ok(has_text(rt, "Hosts") && has_text(rt, "~/.ssh/config"), "its tab says Hosts, and where they come from");
    {   // the link: what a probe found shows on the row and in the detail
        const auto& sel = rt.model().ssh.book.hosts[static_cast<std::size_t>(rt.model().ssh.manager.ui.sel)];
        rt.send(A::Msg{A::LinkProbed{sel.alias, true, 23, ""}});
        rt.tick();
        const auto hs = hand::detail::host_rows(rt.model());
        const auto& row = hs[static_cast<std::size_t>(rt.model().ssh.manager.ui.sel)];
        ok(row.link == dsl::SshHost::Link::up && row.rtt_ms == 23 && has_text(rt, "23 ms round trip"), "a probed host is reachable, with its round trip");
        rt.send(A::Msg{A::LinkProbed{sel.alias, false, -1, "key login refused"}});
        rt.tick();
        ok(has_text(rt, "unreachable \u00B7 key login refused"), "a refusing host says why");
    }
    // a new host: n, fields by typing and tab, a bad tunnel refused
    const std::size_t n0 = rt.model().ssh.book.hosts.size();
    rt.press_key(K::n);
    rt.tick();
    ok(rt.model().ssh.manager.ui.editing && rt.model().ssh.manager.ui.edit_host < 0, "n starts a new host");
    rt.type("metrics"); rt.press_key(K::tab);
    rt.type("10.0.9.7"); rt.press_key(K::tab);
    rt.type("deploy"); rt.press_key(K::tab);
    rt.type("2222");
    for (int i = 0; i < 6; ++i) rt.press_key(K::tab);   // jump, key, folder, env, tags -> tunnels
    rt.type("L99999");
    rt.press_key(K::enter);
    rt.tick();
    ok(rt.model().ssh.manager.ui.editing && !rt.model().ssh.manager.ui.error.empty() && rt.model().ssh.book.hosts.size() == n0,
       "a bad tunnel (port 99999) is refused, with why");
    for (int i = 0; i < 6; ++i) rt.press_key(K::backspace);
    rt.type("L3000:grafana:3000");
    rt.press_key(K::enter);
    rt.tick();
    {
        const auto& hb = rt.model().ssh.book.hosts;
        const auto* made = hb.size() == n0 + 1 ? &hb.back() : nullptr;
        ok(!rt.model().ssh.manager.ui.editing && made && made->alias == "metrics" && made->hostname == "10.0.9.7" && made->user == "deploy" &&
               made->port == 2222 && made->forwards.size() == 1 && made->forwards[0] == "L3000:grafana:3000" &&
               made->source == hand::HostSource::saved,
           "enter saves the new host, every field and its tunnel");
        if (made) {
            std::string j;
            for (const auto& a : hand::ssh_argv(*made, rt.model().ssh.book, {.multiplex = false, .keepalive = false})) j += a + " ";
            ok(j.find("-L 3000:grafana:3000") != std::string::npos && j.find("-p 2222") != std::string::npos && j.find("deploy@10.0.9.7") != std::string::npos,
               "connecting runs ssh -L 3000:grafana:3000 -p 2222 deploy@10.0.9.7");
        }
    }
    rt.press_key(K::p);
    rt.tick();
    ok(!rt.model().ssh.book.hosts.empty() && rt.model().ssh.book.hosts.back().pinned, "p pins the selected host");
    rt.press_key(K::del);
    rt.tick();
    ok(rt.model().ssh.manager.ui.confirm_delete && rt.model().ssh.book.hosts.size() == n0 + 1, "delete asks first");
    rt.press_key(K::del);
    rt.tick();
    ok(rt.model().ssh.book.hosts.size() == n0, "...and deletes on the second press");
    // type a name, enter: connected in a new tab, beside the one you came from
    const std::size_t t0 = rt.model().tab_count();
    rt.type("/gpu");
    rt.press_key(K::enter);
    for (int i = 0; i < 6; ++i) rt.tick();
    ok(!rt.model().ssh.manager.open && rt.model().tab_count() == t0 + 1 && rt.model().tab().remote && rt.model().tab().remote->alias == "gpu-box" &&
           rt.model().tab().link.launched,
       "/ filters as you type, enter connects in a new tab (the hosts tab left behind it)");
    ok(!rt.model().tab().link.answered && rt.model().tab().launch.has_value() == false, "a new ssh tab is connecting until the server says something");
    {
        const auto ti = hand::view::tab_info(rt.model(), rt.model().active());
        ok(ti.process == "ssh" && ti.host == "connecting\u2026" && ti.running && ti.title.find("gpu-box") != std::string::npos,
           "...its tab: the ssh glyph, named for the machine, 'connecting\u2026' turning under it");
    }
    rt.send(A::Msg{A::Output{"Welcome\r\n", rt.model().tab().sid}});
    rt.tick();
    {
        const auto ti = hand::view::tab_info(rt.model(), rt.model().active());
        ok(rt.model().tab().link.answered && ti.host == "gpu-box" && !ti.running, "...its first bytes: connected, the tab says where");
    }
    // the far shell says where it is (OSC 7 names its machine): a new tab and a
    // split from it are on that machine, in that folder (ssh.follow)
    rt.send(A::Msg{A::Output{"\x1b]7;file://gpu-box/srv/app\x1b\\$ ", rt.model().tab().sid}});
    rt.tick();
    ok(hand::detail::remote_cwd(rt.model(), rt.model().tab()) == "/srv/app" &&
           hand::view::tab_info(rt.model(), rt.model().active()).title.find("app") != std::string::npos,
       "the far shell's folder titles the tab (tabs.title folder), as a local one would");
    const SessionId gpu_sid = rt.model().tab().sid;
    rt.press_key(K::t, cs);
    for (int i = 0; i < 4; ++i) rt.tick();
    ok(rt.model().tab().remote && rt.model().tab().remote->alias == "gpu-box" && rt.model().tab().link.launched && rt.model().tab().sid != gpu_sid &&
           hand::view::tab_info(rt.model(), rt.model().active()).title.find("gpu-box") != std::string::npos,
       "ctrl+shift+t on an ssh tab: another shell on that machine");
    rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
    for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
        if (rt.model().at(i).sid == gpu_sid) rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
    rt.tick();
    rt.send(A::Msg{A::SplitPane{true}});
    for (int i = 0; i < 4; ++i) rt.tick();
    ok(rt.model().split() && rt.model().tab().remote && rt.model().tab().remote->alias == "gpu-box" && rt.model().tab().sid != gpu_sid,
       "a split of an ssh pane: another shell there, beside it");
    rt.send(A::Msg{A::ClosePane{rt.model().tab().sid, hand::Confirm::given}});
    rt.tick();
    // ssh fails (255): the tab stays, with its scrollback, and reconnects
    rt.send(A::Msg{A::Exited{255, rt.model().tab().sid}});
    rt.tick();
    ok(rt.model().tab().sid == gpu_sid && rt.model().tab().link.dropped && rt.node_rect(dsl::node_id("ssh.reconnect")).has_value(),
       "a dropped connection keeps the tab and offers to reconnect");
    {
        const auto ti = hand::view::tab_info(rt.model(), rt.model().active());
        ok(ti.host_danger && ti.host == "reconnecting\u2026" && ti.running, "...its tab red, 'reconnecting\u2026' turning");
    }
    rt.press_key(K::a);
    ok(rt.model().tab().input.empty(), "...and no key reaches a pty that is gone");
    rt.press_key(K::enter);
    rt.tick();
    ok(!rt.model().tab().link.dropped && rt.model().tab().sid == gpu_sid, "enter reconnects, in the same tab");
    {   // ...and by itself: a scheduled try that fails backs off, one that holds resets
        const auto drop = [&](double up_for) {
            rt.send(A::Msg{E{[up_for](A::Model& m) { m.tab().link.connected_at = hand::detail::link_clock(m) - up_for; }}});
            rt.send(A::Msg{A::Exited{255, rt.model().tab().sid}});
        };
        drop(60.0);
        const double first = rt.model().tab().link.retry_at - hand::detail::link_clock(rt.model());
        ok(rt.model().tab().link.dropped && first > 0.1 && first < 0.5, "a drop tries again in a quarter of a second");
        // no frames meanwhile (an idle or hidden window draws none): it comes due by the clock anyway
        const bool frames_were = rt.host().frames_on();
        rt.send(A::Msg{E{[](A::Model& m) { m.tab().link.retry_at = hand::detail::link_clock(m) + 0.05; }}});
        (void)rt.settle([](const A::Model& m) { return !m.tab().link.dropped; }, std::chrono::milliseconds(3000));
        ok(!rt.model().tab().link.dropped, "when it is due, it reconnects by itself (a live terminal: a password prompt works)");
        if (rt.model().tab().link.dropped) std::printf("    (frames were %d)\n", frames_were ? 1 : 0);
        drop(1.0);
        const double second = rt.model().tab().link.retry_at - hand::detail::link_clock(rt.model());
        ok(rt.model().tab().link.attempts == 1 && second > 0.5 && second < 1.5, "a try that fails backs off (1 s, then 2, 4 ...)");
        rt.press_key(K::enter);
        rt.tick();
        ok(!rt.model().tab().link.dropped && rt.model().tab().link.attempts == 0, "enter tries now and starts the schedule over");
    }
    rt.send(A::Msg{A::Exited{0, rt.model().tab().sid}});
    for (int i = 0; i < 6; ++i) rt.tick();
    ok(!rt.model().session(gpu_sid), "a clean logout closes the tab");

    // a production host: red frame and tag, and a paste of several lines asks
    if (const auto at = hosts_tab(rt.model())) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*at}}});
    rt.tick();
    ok(rt.model().tab().hosts && rt.model().ssh.manager.open && rt.model().ssh.manager.ui.filter.text == "gpu",
       "back on the hosts tab, it is as you left it");
    rt.send(A::Msg{A::Manager{dsl::SshManagerOp{[](dsl::SshManagerState& st) { st.filtering = false; st.filter.clear(); st.sel = 0; }}}});
    rt.press_key(K::enter);
    for (int i = 0; i < 4; ++i) rt.tick();
    rt.send(A::Msg{A::Output{"$ ", rt.model().tab().sid}});
    rt.tick();
    ok(rt.model().tab().remote && rt.model().tab().remote->alias == "prod-db" && hand::view::tab_info(rt.model(), rt.model().active()).host_danger &&
           has_text(rt, "PROD"),
       "a production host: its tab red, the terminal framed with a PROD tag");
    const auto paste_was = rt.model().cfg.paste_confirm;
    rt.send(A::Msg{E{[](A::Model& mm) { mm.cfg.paste_confirm = hand::PasteConfirm::never; }}});
    rt.send(A::Msg{A::Pasted{"rm -rf /tmp/x\nreboot\n"}});
    rt.tick();
    ok(rt.model().dialog.ask.has_value(), "...and pasting several lines into it asks first, even with paste.confirm never");
    rt.send(A::Msg{E{[paste_was](A::Model& mm) { mm.dialog.ask.reset(); mm.cfg.paste_confirm = paste_was; }}});
    rt.send(A::Msg{A::Exited{0, rt.model().tab().sid}});
    for (int i = 0; i < 4; ++i) rt.tick();

    // "In this tab" (alt+enter): typed at the prompt of the tab you came from
    if (const auto at = hosts_tab(rt.model())) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*at}}});
    rt.send(A::Msg{E{[home](A::Model& mm) { mm.ssh.manager.from = home; }}});
    rt.tick();
    rt.send(A::Msg{A::Manager{dsl::SshManagerOp{[](dsl::SshManagerState& st) { st.sel = 2; }}}});   // build-01
    const std::size_t t1 = rt.model().tab_count();
    const bool home_shell = rt.model().session(home) && rt.model().session(home)->pty;
    rt.press_key(K::enter, Mods{.alt = true});
    rt.tick();
    if (home_shell)
        ok(rt.model().tab().sid == home && rt.model().tab_count() == t1 && rt.model().tab().input.find("ssh build-01") != std::string::npos,
           "alt+enter: typed into the tab you came from, at its prompt");
    else   // the demo's tabs have no shell to type into: a tab of its own
        ok(rt.model().tab_count() == t1 + 1 && rt.model().tab().remote && rt.model().tab().remote->alias == "build-01",
           "alt+enter with no shell to type into: a tab of its own");
    if (!home_shell) {
        rt.send(A::Msg{A::Exited{0, rt.model().tab().sid}});
        for (int i = 0; i < 4; ++i) rt.tick();
    }
    for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
        if (rt.model().at(i).sid == home) rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
    rt.send(A::Msg{E{[](A::Model& mm) { mm.tab().input.clear(); }}});
    // and a typed `ssh` there is noticed: the tab names the machine
    rt.send(A::Msg{A::Probed{{msg::TabProc{.sid = home, .proc = "ssh", .remote = rt.model().ssh.book.hosts[2]}}}});
    rt.tick();
    {
        const auto ti = hand::view::tab_info(rt.model(), rt.model().active());
        ok(rt.model().tab().remote && ti.process == "ssh" && ti.title.find("build-01") != std::string::npos && !rt.model().tab().link.launched,
           "an `ssh build-01` typed at a shell: the tab says where it is");
    }
    rt.send(A::Msg{A::Probed{{msg::TabProc{.sid = home, .proc = "fish"}}}});
    rt.tick();
    ok(!rt.model().tab().remote, "...and stops saying so when it exits");

    // ctrl+shift+h on the hosts tab closes it; the window's chords pass through it
    if (const auto at = hosts_tab(rt.model())) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*at}}});
    rt.tick();
    rt.press_key(K::t, cs);
    rt.tick();
    ok(!rt.model().tab().hosts && !rt.model().ssh.manager.open, "the window's chords still work on it (ctrl+shift+t: a new tab)");
    rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
    rt.tick();
    for (std::size_t i = 0; i < rt.model().tab_count(); ++i)   // somewhere else: the tab you started in
        if (rt.model().at(i).sid == home) rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
    rt.tick();
    rt.press_key(K::h, cs);
    rt.tick();
    if (!rt.model().tab().hosts)
        std::printf("    (tab %zu of %zu, hosts tab %d, ask %d)\n", rt.model().active(), rt.model().tab_count(),
                    hosts_tab(rt.model()) ? static_cast<int>(*hosts_tab(rt.model())) : -1, rt.model().dialog.ask.has_value() ? 1 : 0);
    ok(rt.model().tab().hosts && rt.model().ssh.manager.open, "ctrl+shift+h from elsewhere brings the hosts tab to the front");
    rt.press_key(K::h, cs);
    rt.tick();
    ok(!hosts_tab(rt.model()) && !rt.model().ssh.manager.open && rt.model().tab_count() == tabs0, "...and on it, closes it");

    // a tab kept on a machine whose link is down: it says so, and that nothing is lost
    {
        using S = kept::PlaceNow::State;
        const auto news = [&](S s, int retry_ms = -1) {
            rt.send(A::Msg{A::PlaceNews{{kept::PlaceNow{.name = "dev", .state = s, .detail = s == S::up ? "" : "Connection reset by peer",
                                                        .retry_in_ms = retry_ms, .tabs = 1}}}});
            rt.tick();
        };
        rt.send(A::Msg{A::NewTab{}});
        rt.tick();
        const SessionId kt = rt.model().tab().sid;
        rt.send(A::Msg{E{[](A::Model& mm) {
            mm.tab().place = "dev";
            mm.tab().remote = mm.ssh.book.hosts[2];   // as a tab kept on a host is (ssh.keep_there)
        }}});
        news(S::up);
        ok(!hand::detail::place_down(rt.model(), rt.model().tab()) && !rt.node_rect(dsl::node_id("place.reconnect")).has_value(),
           "a tab kept on dev, its link up: nothing over it");
        {   // dev is far: what is typed there is drawn before its echo is here (hand/app/ahead.hpp; hand-mobile's test_ahead has the rest)
            const auto far = [&](std::uint32_t ms) {
                rt.send(A::Msg{A::PlaceNews{{kept::PlaceNow{.name = "dev", .state = S::up, .tabs = 1, .rtt_ms = ms}}}});
            };
            const auto prints = [&](const char* s) { rt.send(A::Msg{A::Output{s, kt}}); };
            const auto row = [&] {   // the cursor's row as it is drawn, the cursor in it as |
                const auto& g = hand::view::screen_grid(rt.model(), rt.model().tab());
                std::string s;
                const auto& cells = g.lines[static_cast<std::size_t>(g.cursor_row)].cells;
                for (std::size_t i = 0; i < cells.size(); ++i) { if (static_cast<int>(i) == g.cursor_col) s += '|'; s += cells[i].text; }
                return s.substr(0, s.find_last_not_of(' ') + 1);
            };
            const auto is = [&](const std::string& want, const char* what) {
                const std::string got = row();
                ok(got == want, what);
                if (got != want) std::printf("    (\"%s\", not \"%s\")\n", got.c_str(), want.c_str());
            };
            const bool starting = rt.model().tab().starting;
            rt.send(A::Msg{E{[](A::Model& mm) { mm.tab().starting = true; }}});   // (it takes keys)
            far(300);
            prints("\x1b[2J\x1b[H$ ");
            rt.type("git");
            is("$ |", "typed at a tab 300 ms away: nothing is drawn before the line has echoed anything");
            prints("g");
            is("$ git|", "...one letter echoed, and the rest of what was typed is there");
            rt.window().drive_frames(true);
            for (int i = 0; i < 120; ++i) rt.tick();
            for (const char* k : {" ", "l", "o"}) { rt.type(k); rt.tick(); }
            is("$ git lo|", "...and every key after it at once");
            ok(std::fabs(rt.model().tab().cur_x - 8.0f) < 0.001f && !rt.model().tab().trail.moving, "...the cursor with it, no glide and no trail");
            for (int i = 0; i < 120; ++i) rt.tick();
            ok(hand::frames_wanted_by(rt.model()).empty() && !rt.host().frames_on(), "...and nothing keeps animating while the echo is on its way");
            rt.window().drive_frames(false);
            rt.press_key(K::backspace);
            is("$ git l|", "...a letter taken back, too");
            news(S::retrying, 4000);
            is("$ g|", "...its link drops: only what the program said stands");
            far(300);
            prints("it lo\b \b");
            is("$ git l|", "...the echoes come: the line is as it was drawn");
            rt.press_key(K::enter);
            prints("\r\nPassword: ");
            rt.type("hunter2");
            is("Password: |", "...what a program keeps to itself is never drawn");
            prints("\r\n$ a");
            rt.send(A::Msg{E{[](A::Model& mm) { mm.tab().place.clear(); mm.tab().remote.reset(); }}});
            rt.type("b");
            prints("b");
            rt.type("c");
            is("$ ab|", "a tab that runs here: its shell alone says what is on it");
            rt.send(A::Msg{E{[starting](A::Model& mm) {
                mm.tab().place = "dev";
                mm.tab().remote = mm.ssh.book.hosts[2];
                mm.tab().starting = starting;
                mm.tab().input.clear();
            }}});
            rt.tick();
        }
        news(S::retrying, 4000);
        ok(hand::detail::place_down(rt.model(), rt.model().tab()) && rt.node_rect(dsl::node_id("place.reconnect")).has_value() &&
               has_text(rt, "lost dev") && has_text(rt, "still running there") && has_text(rt, "reconnecting in ") &&
               has_text(rt, "Connection reset by peer"),
           "its link drops: a card says so, when it tries again, why -- and that the tab runs on there");
        if (!has_text(rt, "lost dev") || !has_text(rt, "Connection reset by peer"))
            std::printf("    (down %d card %d lost %d running %d reset %d; tab %s)\n", hand::detail::place_down(rt.model(), rt.model().tab()) ? 1 : 0,
                        rt.node_rect(dsl::node_id("place.reconnect")).has_value() ? 1 : 0, has_text(rt, "lost dev") ? 1 : 0,
                        has_text(rt, "still running there") ? 1 : 0, has_text(rt, "Connection reset by peer") ? 1 : 0, rt.model().tab().title.c_str());
        ok(!rt.node_rect(dsl::node_id("place.close")).has_value(), "...with no close on it (closing from here could not reach it)");
        const std::string in0 = rt.model().tab().input;
        rt.type("rm -rf build");
        rt.press_key(K::backspace);
        ok(rt.model().tab().input == in0, "...and nothing typed goes into the void meanwhile");
        rt.press_key(K::enter);
        ok(rt.model().ssh.places.at("dev").now.state == S::connecting && has_text(rt, "reconnecting now"), "enter: it tries now");
        news(S::up);
        ok(!hand::detail::place_down(rt.model(), rt.model().tab()) && rt.model().toast.card && rt.model().toast.card->title.find("dev is back") != std::string::npos,
           "back: the card goes, and a word says the tab carried on");
        rt.press_key(K::t, cs);   // another tab in front: a drop there is told in the corner
        rt.tick();
        news(S::retrying, 2000);
        ok(rt.model().toast.card && rt.model().toast.card->title.find("lost dev") != std::string::npos &&
               hand::view::tab_info(rt.model(), *rt.model().tab_of(kt)).host_danger,
           "...a drop while another tab is in front: the corner says so, and the tab's own line turns");
        // a window on another computer takes the tab kept on dev: this one says so and offers it back
        const SessionId other = rt.model().tab().sid;
        rt.send(A::Msg{E{[kt](A::Model& mm) {
            mm.each_session([&](hand::Session& se) {
                if (se.sid == kt) { se.kept_tab = 77; se.kept_address.clear(); }
            });
        }}});
        rt.send(A::Msg{A::PlaceNews{{kept::PlaceNow{.name = "dev", .state = S::up, .tabs = 1, .elsewhere = {77}}}}});
        rt.tick();
        ok(rt.model().toast.card && rt.model().toast.card->title.find("open on another computer") != std::string::npos &&
               hand::view::tab_info(rt.model(), *rt.model().tab_of(kt)).host == "open on another computer",
           "another computer's window takes a tab kept on dev: the corner says so, and the tab's line");
        if (const auto i = rt.model().tab_of(kt)) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*i}}});
        rt.tick();
        ok(rt.node_rect(dsl::node_id("place.take")).has_value() && has_text(rt, "open on another computer") && has_text(rt, "nothing is lost"),
           "...in front: a card says a window there follows it now, and offers it back");
        {   // tabs.mirror: what it shows there now, live, in place of the still -- one line at its foot, the screen left to read
            hand::Term far(60, 12, rt.model().palette, 0);
            (void)far.feed("typed-over-there\r\n");
            rt.send(A::Msg{A::TabLook{.address = rt.model().tab().kept_address, .tab = 77, .cols = 60, .rows = 12, .pack = far.pack()}});
            rt.tick();
            const auto& se = rt.model().tab();
            const bool live = se.mirror != nullptr && se.mirror_cols == 60 && !se.mirror->lines.empty() && !se.mirror->lines.front().cells.empty() &&
                              se.mirror->lines.front().cells.front().text == "t" && &hand::view::screen_grid(rt.model(), se) == se.mirror.get() &&
                              has_text(rt, "live") && !has_text(rt, "nothing is lost") && rt.node_rect(dsl::node_id("place.take")).has_value();
            rt.send(A::Msg{E{[](A::Model& mm) { mm.cfg.tabs_mirror = false; }}});
            rt.tick();
            const bool still = has_text(rt, "nothing is lost") && &hand::view::screen_grid(rt.model(), rt.model().tab()) != rt.model().tab().mirror.get();
            rt.send(A::Msg{E{[](A::Model& mm) { mm.cfg.tabs_mirror = true; }}});
            rt.tick();
            ok(live && still, "...tabs.mirror: the tab is followed live here while it is open there (its screen now, take back at its foot); off, a still of it and the card");
            if (!(live && still)) std::printf("    (live %d, still %d, mirror %d)\n", live, still, se.mirror != nullptr);
            // asked back and not had: why, in that machine's words
            rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});
            rt.send(A::Msg{A::PlaceNews{{kept::PlaceNow{.name = "dev", .state = S::up, .tabs = 1, .elsewhere = {77}, .refused_tab = 77,
                                                        .refused = "the window that has it did not let go", .refusals = 1}}}});
            const bool said = rt.model().toast.card && rt.model().toast.card->title.find("stays on dev") != std::string::npos &&
                              rt.model().toast.card->body.find("did not let go") != std::string::npos;
            rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});
            rt.send(A::Msg{A::PlaceNews{{kept::PlaceNow{.name = "dev", .state = S::up, .tabs = 1, .elsewhere = {77}, .rtt_ms = 3, .refused_tab = 77,
                                                        .refused = "the window that has it did not let go", .refusals = 1}}}});
            ok(said && !rt.model().toast.card, "...a tab asked back from dev and not had: why is said here, in dev's words, once");
            rt.tick();
        }
        const std::string in1 = rt.model().tab().input;
        rt.send(A::Msg{E{[](A::Model& mm) { mm.cfg.tabs_type_takes = false; }}});
        rt.type("ls");
        ok(rt.model().tab().input == in1 && hand::detail::taken_elsewhere(rt.model(), rt.model().tab()), "...tabs.type_takes off: nothing typed goes to a tab someone else is looking at");
        {   // on (the default): the tab follows the keyboard you are at -- typed in, it is here again, and what was typed is its program's
            const auto dev_was = rt.model().ssh.places.at("dev").now;
            rt.send(A::Msg{E{[](A::Model& mm) { mm.cfg.tabs_type_takes = true; }}});
            rt.tick();
            const bool says = has_text(rt, "type to have it here");
            const auto asked = A::on(rt.model(), mayag::TextEvent{.text = "l"});
            const auto* group = asked ? std::get_if<hand::msg::SshMsg>(&*asked) : nullptr;
            const auto* take = group != nullptr ? std::get_if<A::TakeBack>(group) : nullptr;
            const bool wants = take != nullptr && take->sid == rt.model().tab().sid && take->type == "l";
            rt.type("ls");
            const bool here = !hand::detail::taken_elsewhere(rt.model(), rt.model().tab());   // (no program in this tab: what was typed has nowhere to wait)
            ok(says && wants && here, "...tabs.type_takes: typing in it asks for it back, with what was typed for its program");
            if (!(says && wants && here)) std::printf("    (says %d, wants %d, here %d)\n", says, wants, here);
            rt.send(A::Msg{E{[in1](A::Model& mm) { mm.tab().input = in1; }}});
            rt.send(A::Msg{A::PlaceNews{{dev_was}}});   // (taken there again, for the next check)
            rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});
            rt.tick();
        }
        rt.press_key(K::enter);
        rt.tick();
        ok(!hand::detail::taken_elsewhere(rt.model(), rt.model().tab()) && !rt.node_rect(dsl::node_id("place.take")).has_value(),
           "...enter takes it back: the card goes");
        if (const auto i = rt.model().tab_of(other)) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*i}}});
        // just connected to dev, where a window has tabs open: once, a word offers to bring them here
        {
            using O = kept::PlaceNow::Open;
            const auto there = [&](std::vector<O> open) {   // (77: the tab this window had from dev, now in that window too)
                std::vector<std::uint64_t> ids;
                for (const O& t : open) ids.push_back(t.tab);
                rt.send(A::Msg{A::PlaceNews{{kept::PlaceNow{.name = "dev", .state = S::up, .tabs = 3, .elsewhere = std::move(ids), .open = std::move(open)}}}});
            };
            const std::vector<O> three{O{.tab = 91, .title = "xibe"}, O{.tab = 92, .program = "nvim"}, O{.tab = 77, .title = "mine"}};
            there(three);
            rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});   // (the word that 77 went)
            there(three);
            ok(!rt.model().toast.card, "tabs open in a window on dev, long connected: no word (they are in the menu)");
            rt.send(A::Msg{A::KeptTabs{.place = "dev"}});   // a tab there just opened: none free to come back by itself
            const auto& card = rt.model().toast.card;
            ok(card && card->action == "bring here" && card->title == "2 tabs are open on dev" && card->body.find("xibe, nvim") != std::string::npos,
               "connecting to a machine where tabs are open in a window: a word names them and offers to bring them here");
            rt.send(A::Msg{E{[kt](A::Model& mm) { mm.menu = hand::MenuModel{.open = true, .kind = hand::MenuModel::Kind::pane, .sid = kt}; }}});
            int listed = 0;
            bool all = false, own = false;
            for (const auto& act : hand::detail::menu_actions(rt.model())) {
                listed += act.label == "Bring here \u00b7 xibe" || act.label == "Bring here \u00b7 nvim" ? 1 : 0;
                all = all || act.label == "Bring all 2 here";
                own = own || act.label.find("mine") != std::string::npos;
            }
            rt.send(A::Msg{E{[](A::Model& mm) { mm.menu.open = false; }}});
            ok(listed == 2 && all && !own, "...the menu lists each under OPEN ON dev, and all of them; not the one this window has");
            {
                using W = mayag::dsl::SshHost::Tab::Where;
                rt.send(A::Msg{E{[](A::Model& mm) { hand::Host h; h.alias = h.hostname = "dev"; mm.ssh.book.hosts.push_back(h); }}});   // (the page lists the book's hosts)
                int there_n = 0, mine_n = 0;
                for (const auto& row : hand::detail::host_rows(rt.model()))
                    if (row.alias == "dev")
                        for (const auto& t : row.tabs) (t.where == W::open_there ? there_n : mine_n) += 1;
                rt.send(A::Msg{E{[](A::Model& mm) { mm.ssh.book.hosts.pop_back(); }}});
                ok(there_n == 3 && mine_n == 0, "...the hosts page lists dev's tabs one by one: the ones a window there shows, the one this window had among them");
                if (there_n != 3 || mine_n != 0) std::printf("    (there %d, mine %d)\n", there_n, mine_n);
            }
            rt.press_key(K::r, cs);
            ok(!rt.model().toast.card, "...ctrl+shift+r takes the offer up");
            rt.send(A::Msg{A::KeptTabs{.place = "dev"}});
            there(three);
            ok(!rt.model().toast.card, "...offered once a run per machine");
            there({});
            rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});
        }
        // `ssh dev` typed in a plain tab: once, a word offers a tab kept on dev
        {
            const auto cfg_was = rt.model().cfg;
            const bool keeper_was = rt.model().env.keeper;
            rt.send(A::Msg{E{[](A::Model& mm) { mm.cfg.tabs_keep = mm.cfg.ssh_keep_there = true; mm.env.keeper = true; mm.ssh.offered.clear(); }}});
            const hand::Host dev = rt.model().ssh.book.hosts[2];
            const SessionId plain = rt.model().at(0).sid;   // the window's first tab: a plain local shell
            rt.send(A::Msg{A::Probed{{hand::msg::TabProc{.sid = plain, .proc = "ssh", .remote = dev}}}});
            const bool offered = rt.model().toast.card && rt.model().toast.card->action == "keep on " + dev.alias;
            rt.send(A::Msg{A::Probed{{hand::msg::TabProc{.sid = plain, .proc = "fish"}}}});
            rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});
            rt.send(A::Msg{A::Probed{{hand::msg::TabProc{.sid = plain, .proc = "ssh", .remote = dev}}}});
            ok(offered && !rt.model().toast.card, "ssh " + dev.alias + " typed in a plain tab: a word offers a tab kept there -- once a run");
            // ...and a host without hand: the menu offers to put this one there; done, its tabs are kept there
            rt.send(A::Msg{A::Probed{{hand::msg::TabProc{.sid = plain, .proc = "ssh", .remote = dev}}}});
            rt.send(A::Msg{E{[dev](A::Model& mm) {
                mm.ssh.not_there[dev.alias] = "hand is not installed there";
                mm.menu.open = true;
                mm.menu.kind = hand::MenuModel::Kind::pane;
                mm.menu.sid = mm.at(0).sid;
                hand::detail::activate(mm, 0);
            }}});
            bool offers_put = false;
            for (const auto& act : hand::detail::menu_actions(rt.model())) offers_put = offers_put || act.label == "Put hand on " + dev.alias;
            rt.send(A::Msg{E{[](A::Model& mm) { mm.menu.open = false; }}});
            rt.send(A::Msg{A::HandInstalled{.alias = dev.alias, .ok = true, .what = "hand 0.4.0"}});
            ok(offers_put && !rt.model().ssh.not_there.contains(dev.alias) && rt.model().toast.card &&
                   rt.model().toast.card->title == "hand 0.4.0 is on " + dev.alias,
               "a host without hand: the menu puts this hand there; done, new tabs there are kept there");
            if (const auto i = rt.model().tab_of(other)) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*i}}});
            rt.send(A::Msg{A::Probed{{hand::msg::TabProc{.sid = plain, .proc = "fish"}}}});
            rt.send(A::Msg{E{[cfg_was, keeper_was](A::Model& mm) {
                mm.cfg = cfg_was;
                mm.env.keeper = keeper_was;
                mm.ssh.offer.clear();
            }}});
        }
        // ssh asks on dev's behalf (its keeper's askpass): a sheet over
        // everything; what is typed goes into it, never drawn; enter answers
        {
            using Q = hand::kept::Question;
            const std::string in2 = rt.model().tab().input;
            rt.send(A::Msg{A::PlaceAsks{Q{.address = "/nowhere", .id = 7, .place = "dev", .text = "ayush@dev's password: "}}});
            rt.tick();
            const bool shown = rt.node_rect(dsl::part_id("question", 1)).has_value() && has_text(rt, "Sign in to dev") &&
                               has_text(rt, "ayush@dev's password");
            rt.type("hunter2");
            rt.press_key(K::backspace);
            rt.tick();
            const bool masked = !has_text(rt, "hunter") && has_text(rt, "\u2022\u2022\u2022\u2022\u2022\u2022") &&
                                !has_text(rt, "\u2022\u2022\u2022\u2022\u2022\u2022\u2022");
            ok(shown && masked && rt.model().ssh.draft == "hunter" && rt.model().tab().input == in2,
               "ssh asks for dev's password: a sheet over the window takes the keys, and shows a dot a character, never the text");
            rt.press_key(K::enter);
            rt.tick();
            ok(rt.model().ssh.questions.empty() && rt.model().ssh.draft.empty() && !rt.node_rect(dsl::part_id("question", 1)).has_value(),
               "...enter sends it: the sheet goes, the draft is wiped");
            rt.send(A::Msg{A::PlaceAsks{Q{.address = "/nowhere", .id = 8, .place = "dev",
                                          .text = "The authenticity of host 'dev' can't be established.\nED25519 key fingerprint is SHA256:abc.\n"
                                                  "Are you sure you want to continue connecting (yes/no/[fingerprint])? ",
                                          .kind = Q::Kind::confirm}}});
            rt.tick();
            const bool fp = has_text(rt, "First time on dev") && has_text(rt, "SHA256:abc") && !has_text(rt, "Are you sure");
            rt.send(A::Msg{A::PlaceAsks{Q{.address = "/nowhere", .id = 8, .done = true}}});
            rt.tick();
            ok(fp && rt.model().ssh.questions.empty() && !has_text(rt, "First time on dev"),
               "a new host key: its fingerprint to compare; answered in another window, it goes here too");
        }
        rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
        if (const auto i = rt.model().tab_of(kt)) rt.send(A::Msg{A::CloseTab{hand::TabIndex{*i}, hand::Confirm::given}});
        rt.send(A::Msg{A::ClosedDue{0}});
        rt.send(A::Msg{E{[](A::Model& mm) { mm.ssh.places.clear(); }}});
        rt.tick();
        ok(rt.model().tab_count() == tabs0, "...(its tabs closed again)");
    }
    // ── the tabs page (ctrl+shift+l): every tab that runs, wherever it is shown ──
    {
        using R = kept::Row;
        using O = kept::PlaceNow::Open;
        using W = hand::detail::TabRow::Where;
        const SessionId from = rt.model().tab().sid;
        rt.send(A::Msg{A::KeptNews{"", {R{.id = 901, .title = "build", .cwd = "/src", .shown = true}, R{.id = 902, .program = "htop"},
                                        R{.id = 903, .program = "nvim", .shown = true}, R{.id = 911, .title = "train", .place = "dev"},
                                        R{.id = 912, .title = "logs", .place = "dev"}}}});
        rt.send(A::Msg{A::LentNews{"", {O{.tab = 903, .program = "nvim", .by = "laptop"}}}});
        rt.send(A::Msg{A::PlaceNews{{kept::PlaceNow{.name = "dev", .state = kept::PlaceNow::State::up, .tabs = 2, .elsewhere = {911}, .open = {O{.tab = 911, .title = "train"}}}}}});
        rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});
        rt.press_key(K::l, cs);
        rt.tick();
        const auto rows = hand::detail::tab_rows(rt.model());
        const auto where = [&](std::uint64_t id) -> std::optional<W> {
            for (const auto& r : rows)
                if (r.tab == id && r.sid == hand::kNoSession) return r.where;
            return std::nullopt;
        };
        ok(rt.model().tab().tabs_page && rt.model().tab_count() == tabs0 + 1 && has_text(rt, "THIS COMPUTER") && has_text(rt, "DEV"),
           "ctrl+shift+l: the tabs page, a tab of its own: this computer and each machine it reaches");
        ok(where(901) == W::window && where(902) == W::background && where(903) == W::lent && where(911) == W::there && where(912) == W::background &&
               has_text(rt, "in another window") && has_text(rt, "on laptop") && has_text(rt, "in a window there") && has_text(rt, "in the background there"),
           "...every tab that runs, with where it is shown: this window, another, the background, another computer, a window there");
        const int sel = rt.model().ssh.tabs_page.sel;
        ok(sel >= 0 && sel < static_cast<int>(rows.size()) && rows[static_cast<std::size_t>(sel)].sid == from, "...it starts on the tab you came from");
        {   // the preview: a look for the selected row is its screen; one for a row the keys left is dropped
            hand::Term scr(40, 6, rt.model().palette, 0);
            (void)scr.feed("previewed-screen\r\n");
            const auto at = [&](std::uint64_t id) {
                const auto all = hand::detail::tab_rows(rt.model());
                for (std::size_t i = 0; i < all.size(); ++i)
                    if (all[i].tab == id) return static_cast<int>(i);
                return -1;
            };
            const auto look_of = [&](std::uint64_t id) -> const hand::SshModel::TabsPage::Look* {
                for (const auto& k : rt.model().ssh.tabs_page.looks)
                    if (k.tab == id) return &k;
                return nullptr;
            };
            const int was = rt.model().ssh.tabs_page.sel;
            rt.send(A::Msg{A::TabsNav{.to = at(902)}});
            rt.send(A::Msg{A::TabLook{.address = "", .tab = 911, .cols = 40, .rows = 6, .pack = scr.pack()}});
            const bool other = look_of(911) == nullptr;
            rt.send(A::Msg{A::TabLook{.address = "", .tab = 902, .cols = 40, .rows = 6, .pack = scr.pack()}});
            const auto* look = look_of(902);
            const bool mine = look != nullptr && look->grid && look->grid->cols == 40 && !look->grid->lines.empty() && look->grid->lines.front().cells.size() == 40 &&
                              look->grid->lines.front().cells.front().text == "p";
            rt.send(A::Msg{A::TabLook{.address = "", .tab = 902, .why = "its link is down"}});
            const bool still = look_of(902) != nullptr && look_of(902)->grid != nullptr && look_of(902)->why == "its link is down";
            rt.send(A::Msg{A::TabLook{.address = "", .tab = 902, .cols = 40, .rows = 6, .pack = "not a pack"}});
            const bool junk = look_of(902) != nullptr && look_of(902)->why == "its screen could not be read";
            // (a pack made at another size than it says: a window would size a screen to the pack's)
            hand::Term wide(300, 100, rt.model().palette, 0);
            rt.send(A::Msg{A::TabLook{.address = "", .tab = 912, .cols = 40, .rows = 6, .pack = wide.pack()}});
            rt.send(A::Msg{A::TabsNav{.to = at(912)}});
            rt.send(A::Msg{A::TabLook{.address = "", .tab = 912, .cols = 40, .rows = 6, .pack = wide.pack()}});
            const bool lied = look_of(912) != nullptr && !look_of(912)->grid && look_of(912)->why == "its screen could not be read";
            rt.send(A::Msg{A::TabsNav{.to = at(902)}});
            ok(other && mine && still && junk && lied && rt.model().ssh.tabs_page.looks.size() == 2,
               "...its preview: a look at the selected tab is its screen; one for another row is dropped; none now, the last stays as a still; a damaged one, or one not the size it says, is refused");
            // another window takes the selected tab: it moves up its machine's rows, and the keys stay on it
            const std::vector<R> first{R{.id = 901, .title = "build", .cwd = "/src", .shown = true}, R{.id = 902, .program = "htop"}, R{.id = 903, .program = "nvim", .shown = true},
                                       R{.id = 911, .title = "train", .place = "dev"}, R{.id = 912, .title = "logs", .place = "dev"}};
            std::vector<R> taken = first;
            taken[1].shown = true;
            const int line0 = at(902);
            rt.send(A::Msg{A::KeptNews{"", taken}});
            const auto after = hand::detail::tab_rows(rt.model());
            const int on = rt.model().ssh.tabs_page.sel;
            ok(at(902) != line0 && on == at(902) && after[static_cast<std::size_t>(on)].where == W::window,
               "...a tab that moves in the list (another window took it) keeps the selection: the keys are on a tab, not a line");
            rt.send(A::Msg{A::KeptNews{"", first}});
            rt.send(A::Msg{A::TabsNav{.to = was}});
        }
        {   // what each tab shows now (a glance from its keeper): on its row, and what is typed finds a tab by it
            using G = A::TabGlance;
            const auto row = [&](std::uint64_t id) -> std::optional<hand::detail::TabRow> {
                for (const auto& r : hand::detail::tab_rows(rt.model()))
                    if (r.tab == id && r.sid == hand::kNoSession) return r;
                return std::nullopt;
            };
            rt.send(A::Msg{G{.address = "", .tab = 911, .at = 10, .text = "$ python train.py\nepoch 3/40   loss 0.52\n\u276F"}});
            rt.send(A::Msg{G{.address = "", .tab = 902, .at = 10, .text = "  1[|||  12%]\nF1Help F2Setup", .full = true}});
            rt.send(A::Msg{G{.address = "", .tab = 424242, .at = 1, .text = "nobody's"}});
            rt.tick();
            const auto train = row(911), top = row(902);
            ok(train && train->tail == "epoch 3/40 loss 0.52" && !train->printing && has_text(rt, "epoch 3/40 loss 0.52") && top && top->tail.empty() && !has_text(rt, "F1Help"),
               "...each row says what its tab shows now: its last line that says something (not a bare prompt); a program that owns the screen says none");
            rt.send(A::Msg{G{.address = "", .tab = 911, .at = 20, .text = "$ python train.py\nepoch 3/40   loss 0.52\nepoch 4/40   loss 0.47"}});
            rt.tick();
            ok(row(911) && row(911)->tail == "epoch 4/40 loss 0.47" && row(911)->printing && has_text(rt, "\u25B8"), "...and marks a tab that is printing, with its new last line");
            const std::size_t all = hand::detail::tab_rows(rt.model()).size();
            rt.type("f2setup");
            rt.tick();
            const auto by_screen = hand::detail::tab_rows(rt.model());
            const bool found = by_screen.size() == 1 && by_screen.front().tab == 902 && by_screen.front().found && by_screen.front().tail == "F1Help F2Setup" && has_text(rt, "F1Help F2Setup");
            rt.press_key(K::escape);
            rt.type("python");
            rt.tick();
            const auto by_line = hand::detail::tab_rows(rt.model());
            ok(found && by_line.size() == 1 && by_line.front().tab == 911 && by_line.front().tail == "$ python train.py",
               "...typing a word that is on a tab's screen finds that tab, and its row says the line");
            rt.press_key(K::escape);
            rt.tick();
            // the tab goes: what it showed goes with it
            const std::vector<R> first{R{.id = 901, .title = "build", .cwd = "/src", .shown = true}, R{.id = 902, .program = "htop"}, R{.id = 903, .program = "nvim", .shown = true},
                                       R{.id = 911, .title = "train", .place = "dev"}, R{.id = 912, .title = "logs", .place = "dev"}};
            std::vector<R> less = first;
            std::erase_if(less, [](const R& r) { return r.id == 911; });
            rt.send(A::Msg{A::KeptNews{"", less}});
            const bool forgot = !rt.model().ssh.tabs_page.glances.contains({"", 911}) && rt.model().ssh.tabs_page.glances.contains({"", 902}) && !rt.model().ssh.tabs_page.glances.contains({"", 424242});
            rt.send(A::Msg{A::KeptNews{"", first}});
            rt.tick();
            ok(forgot && hand::detail::tab_rows(rt.model()).size() == all && row(911) && row(911)->tail.empty(), "...a tab that ended takes what it showed with it");
        }
        {   // the pointer on a row is on that tab (its screen beside the list); the keys go on from there, the pointer at rest
            const int n = static_cast<int>(hand::detail::tab_rows(rt.model()).size());
            const int was = rt.model().ssh.tabs_page.sel;
            const int to = was == 1 ? 2 : 1;
            rt.window().move_to(rt.host().center_of(dsl::part_id("tabsp", static_cast<std::size_t>(to))));
            rt.tick();
            const bool on = rt.model().ssh.tabs_page.sel == to;
            rt.press_key(K::down);
            rt.tick();
            rt.tick();
            ok(on && rt.model().ssh.tabs_page.sel == std::min(to + 1, n - 1), "...the pointer on a row selects its tab, as the arrows would; a key then moves on, the pointer at rest");
            if (!on) std::printf("    (sel %d, wanted %d of %d)\n", rt.model().ssh.tabs_page.sel, to, n);
            rt.window().move_to(mayag::Vec2{3.0f, 3.0f});
            rt.send(A::Msg{A::TabsNav{.to = was}});
            rt.tick();
        }
        {   // managed from the list: marks (tab, as fzf), an end asked twice, esc that takes back one thing at a time
            using Act = A::TabsAct;
            const auto rows_now = [&] { return hand::detail::tab_rows(rt.model()); };
            const auto idx = [&](std::uint64_t id) {
                const auto all = rows_now();
                for (std::size_t i = 0; i < all.size(); ++i)
                    if (all[i].tab == id && all[i].sid == hand::kNoSession) return static_cast<int>(i);
                return -1;
            };
            const auto row = [&](std::uint64_t id) { return rows_now()[static_cast<std::size_t>(idx(id))]; };
            const int was = rt.model().ssh.tabs_page.sel;
            rt.send(A::Msg{A::TabsNav{.to = idx(902)}});
            rt.press_key(K::tab);
            rt.tick();
            const bool one = row(902).marked && rt.model().ssh.tabs_page.sel == idx(902) + 1 && has_text(rt, "1 marked");
            rt.press_key(K::tab);
            rt.press_key(K::tab, Mods{.shift = true});
            rt.tick();
            const int after = rt.model().ssh.tabs_page.sel;
            const std::size_t two = static_cast<std::size_t>(std::ranges::count_if(rows_now(), &hand::detail::TabRow::marked));
            ok(one && two == 2 && after == idx(902) + 1 && has_text(rt, "2 marked") && has_text(rt, "open 2 here"),
               "...tab marks a row and moves on, shift+tab unmarks on the way back; what the keys do next is said for all that are marked");
            if (!(one && two == 2)) std::printf("    (one %d, marked %zu, sel %d)\n", one, two, after);
            rt.press_key(K::a, Mods{.ctrl = true});
            const std::size_t all_marked = static_cast<std::size_t>(std::ranges::count_if(rows_now(), &hand::detail::TabRow::marked));
            const std::size_t all_tabs = static_cast<std::size_t>(std::ranges::count_if(rows_now(), [](const auto& r) { return r.where != W::unlinked; }));
            rt.press_key(K::escape);
            rt.tick();
            ok(all_marked == all_tabs && all_tabs >= 6 && rt.model().ssh.tabs_page.marks.empty() && rt.model().tab().tabs_page,
               "...ctrl+a marks every tab listed; esc unmarks, and the page stays");
            // del: asked twice. Once arms it, said on the row; left alone it lapses; again ends it at its keeper
            rt.send(A::Msg{A::TabsNav{.to = idx(912)}});
            rt.press_key(K::del);
            rt.tick();
            const bool armed = row(912).armed && has_text(rt, "again ends it") && has_text(rt, "again: end it") && !row(912).ending;
            rt.send(A::Msg{Act{.what = Act::Do::disarm, .serial = rt.model().ssh.tabs_page.armed_serial + 7}});   // (another arming's lapse: not this one's)
            const bool held = row(912).armed;
            rt.send(A::Msg{Act{.what = Act::Do::disarm, .serial = rt.model().ssh.tabs_page.armed_serial}});
            const bool lapsed = !row(912).armed;
            rt.press_key(K::del);
            rt.press_key(K::escape);
            rt.tick();
            const bool kept = !row(912).armed && !row(912).ending && rt.model().tab().tabs_page;
            rt.press_key(K::del);
            rt.press_key(K::down);
            rt.press_key(K::up);
            const bool moved_off = !row(912).armed;
            rt.send(A::Msg{A::TabsNav{.to = idx(912)}});   // (were it listed last, down stayed on it and up then left it: the del below must be its own)
            rt.press_key(K::del);
            rt.press_key(K::del);
            rt.tick();
            const bool ending = row(912).ending && !row(912).armed && has_text(rt, "ending\u2026") && row(912).endable();
            const int ending_why = (row(912).ending ? 1 : 0) | (row(912).armed ? 2 : 0) | (has_text(rt, "ending\u2026") ? 4 : 0) | (row(912).endable() ? 8 : 0) | (idx(912) >= 0 ? 16 : 0);
            ok(armed && held && lapsed && kept && moved_off && ending,
               "...del ends a tab without opening it, asked twice: once arms it (said on its row), esc, moving on or a moment's wait takes that back, again ends it");
            if (!(armed && held && lapsed && kept && moved_off && ending))
                std::printf("    (armed %d, held %d, lapsed %d, kept %d, moved off %d, ending %d: its row %d of ending 1, armed 2, said 4, endable 8, listed 16; %zu asked to end, clock %.3f)\n", armed, held, lapsed, kept, moved_off, ending,
                            ending_why, rt.model().ssh.tabs_page.ending.size(), hand::detail::link_clock(rt.model()));
            // its keeper lists it no more: the row goes, the keys stay where they were
            const std::vector<R> first{R{.id = 901, .title = "build", .cwd = "/src", .shown = true}, R{.id = 902, .program = "htop"}, R{.id = 903, .program = "nvim", .shown = true},
                                       R{.id = 911, .title = "train", .place = "dev"}, R{.id = 912, .title = "logs", .place = "dev"}};
            std::vector<R> less = first;
            std::erase_if(less, [](const R& r) { return r.id == 912; });
            const int at912 = idx(912);
            rt.send(A::Msg{A::KeptNews{"", less}});
            const bool gone = idx(912) < 0 && rt.model().ssh.tabs_page.sel == std::min(at912, static_cast<int>(rows_now().size()) - 1);
            rt.send(A::Msg{A::KeptNews{"", first}});
            rt.send(A::Msg{E{[](A::Model& mm) { mm.ssh.tabs_page.ending.clear(); }}});
            // what cannot be done says so, and does nothing: a tab already out of the window to the background, a machine to end
            rt.send(A::Msg{A::TabsNav{.to = idx(902)}});
            rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});
            rt.press_key(K::b, Mods{.ctrl = true});
            const bool said = rt.model().toast.card && rt.model().toast.card->title == "already out of this window";
            const auto act_of = [](const std::optional<A::Msg>& msg) -> std::optional<Act> {
                const auto* group = msg ? std::get_if<hand::msg::SshMsg>(&*msg) : nullptr;
                const auto* act = group != nullptr ? std::get_if<Act>(group) : nullptr;
                return act != nullptr ? std::optional<Act>{*act} : std::nullopt;
            };
            const auto win = act_of(A::on(rt.model(), mayag::KeyEvent{K::enter, Mods{.alt = true}, false}));
            const auto x = act_of(A::on(rt.model(), mayag::Clicked{.node = dsl::part_id("tabsx", static_cast<std::size_t>(idx(902)))}));
            ok(gone && said && win && win->what == Act::Do::window && x && x->what == Act::Do::end && x->row == idx(902),
               "...an ended tab's row goes and the keys stay on its line; ctrl+b on a tab already out of the window says so; alt+enter asks for a window of its own; a row's \u00D7 ends that row");
            if (!(gone && said && win && x)) std::printf("    (gone %d, said %d, win %d, x %d)\n", gone, said, win.has_value(), x.has_value());
            rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); mm.ssh.tabs_page.marks.clear(); mm.ssh.tabs_page.armed.clear(); }}});
            rt.send(A::Msg{A::TabsNav{.to = was}});
            rt.tick();
        }
        {   // a long list: it scrolls, its machine's head stays, all of a machine's tabs end at once (asked twice), and it is unlinked
            using Act = A::TabsAct;
            const auto before = rt.model().ssh.listed;
            const int was = rt.model().ssh.tabs_page.sel;
            const auto frames = [&] { for (int i = 0; i < 4; ++i) rt.tick(); };
            const auto& pg = rt.model().ssh.tabs_page;
            std::vector<R> many{R{.id = 901, .title = "build", .cwd = "/src", .shown = true}, R{.id = 902, .program = "htop"}};
            for (std::uint64_t i = 0; i < 80; ++i) many.push_back(R{.id = 2000 + i, .title = "far-" + std::to_string(i), .place = "dev"});
            rt.send(A::Msg{A::KeptNews{"", many}});
            rt.send(A::Msg{A::TabsNav{.to = 0}});
            frames();
            const bool long_ = pg.scroll.scrollable_y() && pg.scroll.offset.y == 0.0f && has_text(rt, "far-0") && !has_text(rt, "far-79");
            const Vec2 mid = rt.host().center_of(dsl::node_id("tabs.list"));
            rt.window().move_to(mid);
            frames();
            const int sel0 = pg.sel;
            for (int i = 0; i < 12; ++i) { rt.window().scroll(mid, Vec2{0.0f, -60.0f}); rt.tick(); }
            frames();
            ok(long_ && pg.scroll.offset.y > 300.0f && pg.sel == sel0 && has_text(rt, "DEV") && has_text(rt, "80 tabs"),
               "a list longer than the window scrolls with the wheel, its bar beside it: the selected row stays selected, the machine's head stays at the top");
            if (pg.scroll.offset.y <= 300.0f || pg.sel != sel0) std::printf("    (long %d, at %.0f of %.0f, sel %d was %d)\n", long_, pg.scroll.offset.y, pg.scroll.max_offset.y, pg.sel, sel0);
            rt.press_key(K::end);
            frames();
            const bool bottom = has_text(rt, "far-79") && !has_text(rt, "far-0 ") && pg.scroll.offset.y > pg.scroll.max_offset.y - 40.0f;
            rt.press_key(K::up);
            rt.press_key(K::page_up);
            frames();
            const float sel_y = rt.host().center_of(dsl::part_id("tabsp", static_cast<std::size_t>(pg.sel))).y;
            rt.press_key(K::home);
            frames();
            ok(bottom && sel_y > 0.0f && sel_y < rt.model().size.y && pg.sel == 0 && pg.scroll.offset.y == 0.0f, "...and the keys take it along: end, page up, home");
            const auto rows_now = [&] { return hand::detail::tab_rows(rt.model()); };
            const auto count = [&](auto what) { return static_cast<int>(std::ranges::count_if(rows_now(), what)); };
            const auto all0 = rows_now();
            const std::size_t dev0 = static_cast<std::size_t>(std::ranges::find(all0, std::string{"dev"}, &hand::detail::TabRow::machine) - all0.begin());
            const auto click_end = [&] {
                rt.window().click(rt.host().center_of(dsl::part_id("tabsend", dev0)));
                rt.tick();
                rt.tick();
            };
            const bool offered = has_text(rt, "end all 80");
            click_end();
            const int armed = count(&hand::detail::TabRow::armed);
            const bool asks = has_text(rt, "again: end all 80") && count(&hand::detail::TabRow::ending) == 0;
            click_end();
            const int ending = count([](const auto& r) { return r.ending && r.machine == "dev"; });
            ok(offered && armed == 80 && asks && ending == 80 && count(&hand::detail::TabRow::ending) == 80,
               "...a machine's head ends all of its tabs, asked twice, and no other's");
            if (!(offered && armed == 80 && asks && ending == 80)) {
                const Vec2 at = rt.host().center_of(dsl::part_id("tabsend", dev0));
                std::printf("    (offered %d, armed %d, asks %d, ending %d; the head at %.0f,%.0f of %.0fx%.0f, scrolled %.0f)\n", offered, armed, asks, ending,
                            at.x, at.y, rt.model().size.x, rt.model().size.y, pg.scroll.offset.y);
            }
            rt.send(A::Msg{E{[](A::Model& mm) { mm.ssh.tabs_page.ending.clear(); }}});
            rt.send(A::Msg{A::TabsNav{.to = 0}});
            rt.press_key(K::del, Mods{.shift = true});
            const auto held = rows_now();
            const bool background = std::ranges::all_of(held, [](const auto& r) { return r.armed == (r.machine.empty() && r.where == W::background); }) && std::ranges::any_of(held, &hand::detail::TabRow::armed);
            rt.send(A::Msg{Act{.what = Act::Do::disarm}});
            ok(background, "...shift+del, on this computer's, asks to end only those in the background: none a window shows");
            const auto un = A::on(rt.model(), mayag::Clicked{.node = dsl::part_id("tabsun", dev0)});
            const auto* group = un ? std::get_if<hand::msg::SshMsg>(&*un) : nullptr;
            const auto* leave = group != nullptr ? std::get_if<A::UnlinkPlace>(group) : nullptr;
            ok(has_text(rt, "unlink") && leave != nullptr && leave->place == "dev", "...and its head unlinks the machine");
            rt.window().move_to(mayag::Vec2{3.0f, 3.0f});
            rt.send(A::Msg{E{[before](A::Model& mm) { mm.ssh.listed = before; mm.toast.card.reset(); }}});
            rt.send(A::Msg{A::TabsNav{.to = was}});
            frames();
        }
        {   // a machine whose hand is from before tabs could be asked for: its tab in a window there is stuck, and its line offers this hand
            const auto dev_now = rt.model().ssh.places.at("dev").now;
            const auto book0 = rt.model().ssh.book;
            rt.send(A::Msg{E{[](A::Model& mm) {
                if (mm.ssh.book.find("dev") == nullptr) {
                    hand::Host h;
                    h.alias = h.hostname = "dev";
                    mm.ssh.book.hosts.push_back(h);
                }
            }}});
            kept::PlaceNow old = dev_now;
            old.open.clear();   // (it lists none by name: it cannot be asked for them)
            rt.send(A::Msg{A::PlaceNews{{old}}});
            rt.tick();
            const auto all = hand::detail::tab_rows(rt.model());
            const auto first = std::ranges::find_if(all, [](const auto& r) { return r.machine == "dev"; });
            const bool stuck = std::ranges::any_of(all, [](const auto& r) { return r.tab == 911 && r.where == W::stuck && r.verb().empty(); });
            const std::uint64_t chip = dsl::part_id("tabsup", static_cast<std::size_t>(first - all.begin()));
            const auto asks = first != all.end() ? A::on(rt.model(), mayag::Clicked{.node = chip}) : std::nullopt;
            const auto* group = asks ? std::get_if<hand::msg::SshMsg>(&*asks) : nullptr;
            const auto* inst = group != nullptr ? std::get_if<A::InstallHand>(group) : nullptr;
            const bool offered = stuck && has_text(rt, "update hand there") && rt.node_rect(chip).has_value() && inst != nullptr && inst->alias == "dev";
            rt.send(A::Msg{E{[](A::Model& mm) { mm.ssh.installing.insert("dev"); }}});
            rt.tick();
            const bool busy = has_text(rt, "updating hand there\u2026");
            rt.send(A::Msg{A::HandInstalled{.alias = "dev", .ok = true, .what = "hand 9.9"}});
            rt.tick();
            ok(offered && busy && !rt.model().ssh.installing.contains("dev") && has_text(rt, "update hand there"),
               "...a machine whose hand cannot be asked for a tab: the tab says so, and its line puts this hand there (update hand there)");
            if (!(offered && busy)) std::printf("    (stuck %d, offered %d, busy %d)\n", stuck, offered, busy);
            rt.send(A::Msg{A::PlaceNews{{dev_now}}});
            rt.send(A::Msg{E{[book0](A::Model& mm) { mm.ssh.book = book0; mm.toast.card.reset(); }}});
            rt.tick();
        }
        rt.type("htop");
        rt.tick();
        const auto narrowed = hand::detail::tab_rows(rt.model());
        ok(narrowed.size() == 1 && narrowed.front().tab == 902 && rt.model().ssh.tabs_page.filter == "htop" && !has_text(rt, "DEV"),
           "...typing narrows it to what matches");
        rt.press_key(K::escape);
        rt.tick();
        ok(rt.model().tab().tabs_page && rt.model().ssh.tabs_page.filter.empty() && hand::detail::tab_rows(rt.model()).size() == rows.size(),
           "...esc clears what was typed, and stays");
        rt.press_key(K::down);
        rt.press_key(K::up);
        rt.press_key(K::enter);
        rt.tick();
        const auto first = hand::detail::tab_rows(rt.model()).front().sid;
        ok(!rt.model().tab().tabs_page && rt.model().tab_of(first) == rt.model().active() && rt.model().tab_count() == tabs0,
           "...enter on a tab of this window goes to it, and the page, its work done, goes");
        rt.press_key(K::l, cs);
        rt.tick();
        {   // a machine's head: all of its tabs here in one go; a machine been to and not linked: a row that links it
            const auto all = hand::detail::tab_rows(rt.model());
            std::size_t dev_at = all.size();
            for (std::size_t i = all.size(); i-- > 0;)
                if (all[i].machine == "dev") dev_at = i;
            rt.type("dev");   // (narrowed to it: in view whatever else this window has open)
            rt.tick();
            ok(dev_at < all.size() && has_text(rt, "open all 2 here") && rt.node_rect(dsl::part_id("tabsall", 0)).has_value(),
               "...each machine's head has all of its tabs here in one go (shift+enter)");
            ok(has_text(rt, "all in a new window") && rt.node_rect(dsl::part_id("tabswin", 0)).has_value() && has_text(rt, "dev's tabs in a new window"),
               "...or in a window of their own (ctrl+enter): hand --tabs-of dev");
            {   // one machine linked under two names (its alias, its address): the same keeper answers both, its tabs are listed once
                const std::vector<R> local{R{.id = 901, .title = "build", .cwd = "/src", .shown = true}, R{.id = 902, .program = "htop"}, R{.id = 903, .program = "nvim", .shown = true},
                                           R{.id = 911, .title = "train", .place = "dev"}, R{.id = 912, .title = "logs", .place = "dev"}};
                std::vector<R> twice = local;
                twice.push_back(R{.id = 921, .title = "train", .place = "10.0.0.9"});
                twice.push_back(R{.id = 922, .title = "logs", .place = "10.0.0.9"});
                const kept::PlaceNow dev{.name = "dev", .state = kept::PlaceNow::State::up, .tabs = 2, .elsewhere = {911}, .open = {O{.tab = 911, .title = "train"}}};
                rt.send(A::Msg{A::PlaceNews{{dev, kept::PlaceNow{.name = "10.0.0.9", .state = kept::PlaceNow::State::up, .tabs = 2, .same = "dev"}}}});
                rt.send(A::Msg{A::KeptNews{"", twice}});
                rt.send(A::Msg{A::TabsNav{.clear = true}});
                rt.type("dev");
                rt.tick();
                const auto once = hand::detail::tab_rows(rt.model());
                ok(std::ranges::count_if(once, [](const auto& r) { return r.machine == "dev"; }) == 2 && has_text(rt, "also 10.0.0.9") &&
                       std::ranges::none_of(hand::detail::tab_rows(rt.model()), [](const auto& r) { return r.machine == "10.0.0.9"; }),
                   "...a machine linked under two names is one machine: its tabs once, its other name on its line");
                const auto counted = [&] { return hand::view::tab_info(rt.model(), rt.model().active()).cwd; };
                const std::string with_both = counted();
                rt.send(A::Msg{A::KeptNews{"", local}});
                rt.tick();
                ok(rt.model().tab().tabs_page && with_both.ends_with(" running") && with_both == counted() && rt.model().ssh.listed.at("").size() == local.size(),
                   "...and counted once on the page's own tab");
                if (with_both != counted()) std::printf("    (%s with both names, %s with one)\n", with_both.c_str(), counted().c_str());
                rt.send(A::Msg{A::PlaceNews{{dev}}});
                rt.send(A::Msg{A::KeptNews{"", local}});
                rt.send(A::Msg{E{[](A::Model& mm) { mm.toast.card.reset(); }}});
            }
            rt.press_key(K::escape);
            rt.tick();
            const hand::Config cfg0 = rt.model().cfg;
            const bool keeper0 = rt.model().env.keeper;
            rt.send(A::Msg{E{[](A::Model& mm) {
                mm.cfg.tabs_keep = mm.cfg.ssh_keep_there = true;
                mm.cfg.demo = true;   // (no watch on a real keeper from here)
                mm.env.keeper = true;
                mm.ssh.book.hosts.push_back(hand::Host{.alias = "linkbox", .hostname = "far.example", .user = "me", .uses = 2});
                mm.ssh.book.hosts.push_back(hand::Host{.alias = "neverbeen", .hostname = "never.example"});
            }}});
            rt.tick();
            const auto with = hand::detail::tab_rows(rt.model());
            const auto far = std::ranges::find_if(with, [](const auto& r) { return r.machine == "linkbox"; });
            const bool last = far != with.end() && std::all_of(far, with.end(), [](const auto& r) { return r.where == W::unlinked; });
            const bool unseen = std::ranges::none_of(with, [](const auto& r) { return r.machine == "neverbeen"; });
            rt.type("neverb");
            rt.tick();
            const auto typed = hand::detail::tab_rows(rt.model());
            ok(unseen && typed.size() == 1 && typed.front().machine == "neverbeen" && typed.front().where == W::unlinked,
               "...a host never connected to from hand is not listed, until its name is typed");
            rt.press_key(K::escape);
            rt.tick();
            rt.type("linkbox");
            rt.tick();
            ok(far != with.end() && far->where == W::unlinked && far->verb() == "link" && last && has_text(rt, "LINKBOX") &&
                   has_text(rt, "not linked") && std::ranges::none_of(with, [](const auto& r) { return r.machine == "neverbeen"; }),
               "...a machine this one has been to and is not linked to: listed after the tabs, with a row that links it (its tabs are then listed)");
            if (!(far != with.end() && last && has_text(rt, "LINKBOX") && has_text(rt, "not linked")))
                std::printf("    (found %d last %d LINKBOX %d notlinked %d filter '%s' rows %zu page %d where %d by '%s')\n", far != with.end() ? 1 : 0, last ? 1 : 0, has_text(rt, "LINKBOX") ? 1 : 0,
                            has_text(rt, "not linked") ? 1 : 0, rt.model().ssh.tabs_page.filter.c_str(), hand::detail::tab_rows(rt.model()).size(), rt.model().tab().tabs_page ? 1 : 0,
                            far != with.end() ? static_cast<int>(far->where) : -1, far != with.end() ? far->by.c_str() : "");
            rt.send(A::Msg{A::PlaceLinked{.alias = "linkbox", .ok = false, .why = "hand is not installed there"}});
            rt.tick();
            const auto after = hand::detail::tab_rows(rt.model());
            const auto far2 = std::ranges::find_if(after, [](const auto& r) { return r.machine == "linkbox"; });
            ok(far2 != after.end() && far2->verb().empty() && rt.model().toast.card && rt.model().toast.card->action == "install on linkbox" &&
                   has_text(rt, "not installed there"),
               "...it has no hand: its row says so, and a word offers to put this one there");
            rt.send(A::Msg{E{[cfg0, keeper0](A::Model& mm) {
                mm.cfg = cfg0;
                mm.env.keeper = keeper0;
                std::erase_if(mm.ssh.book.hosts, [](const hand::Host& h) { return h.alias == "linkbox" || h.alias == "neverbeen"; });
                mm.ssh.not_there.erase("linkbox");
                mm.ssh.offer_install.clear();
                mm.ssh.tabs_page.filter.clear();
                mm.toast.card.reset();
            }}});
            rt.tick();
        }
        const bool back = rt.model().tab().tabs_page && rt.model().tab_count() == tabs0 + 1;
        rt.press_key(K::l, cs);
        rt.tick();
        ok(back && !rt.model().tab().tabs_page && rt.model().tab_count() == tabs0, "...ctrl+shift+l again brings the page back; on it, closes it");
        rt.send(A::Msg{E{[](A::Model& mm) {
            mm.ssh.listed.clear();
            mm.ssh.out.clear();
            mm.ssh.places.clear();
            mm.toast.card.reset();
        }}});
        rt.tick();
    }
    rt.send(A::Msg{E{[demo_was](A::Model& mm) { mm.cfg.demo = demo_was; }}});
}

}  // namespace hand::cli::checks

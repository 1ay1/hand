// hand::cli::checks — ssh against a real machine: HAND_LIVE_SSH=<host>
// (key login, hand on its PATH or in ~/.local/bin for the places half).
// Skipped when unset: CI has no second computer.
//
//   the window: the hosts page probes the host (its shared connection, a
//   round trip), connects it in a tab, a far shell answers; its folder
//   (OSC 7) titles the tab, a new tab and a split follow it there, the size
//   reaches the far pty, a dropped connection reconnects by itself in the
//   same tab, a tunnel carries bytes, a logout closes the tab
//
//   places (THP over ssh): `hand keep --reach` with the stock recipe, a tab
//   opened there, keys and size, history to a second window, the link killed
//   mid-command resumes with what printed meanwhile, a window's handoff, a
//   flood and a key's round trip, and ssh's password prompt in a window
//
// Never the user's own: this runs with HOME at a scratch folder (ssh's
// shared connections live under it), its own keeper here, and ends what it
// opened there. Linux only (it finds and kills its own ssh in /proc).

#include "suites.hpp"
#include "thp_win.hpp"

#include "../../app/detail.hpp"
#include "../../view/view.hpp"
#include <hand/core/keep.hpp>
#include <hand/core/kept.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>
#include <hand/core/pty.hpp>
#include <hand/ssh/hosts.hpp>

#include <mayag/core/scope.hpp>
#include <mayag/core/sync.hpp>
#include <mayag/core/target.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#if MAYAG_OS_LINUX
#include <csignal>
#include <sys/types.h>
#endif

namespace hand::cli::checks {

using namespace mayag;

#if MAYAG_OS_LINUX
namespace {

using namespace thpw;
namespace fs = std::filesystem;

long long ms_since(Clock::time_point t0) {
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count());
}

/// /proc/N: its parent and its argv, NUL-separated
struct ProcRow { pid_t pid = 0, ppid = 0; std::string cmd; };
std::vector<ProcRow> procs() {
    std::vector<ProcRow> r;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator("/proc", ec)) {
        const std::string name = e.path().filename().string();
        if (name.empty() || !std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; })) continue;
        // a process that ends while it is read fails the read (ESRCH), and
        // libstdc++ throws for that: it is simply not there any more
        try {
            std::ifstream st(e.path() / "stat");
            std::string s((std::istreambuf_iterator<char>(st)), std::istreambuf_iterator<char>());
            const auto rp = s.rfind(')');
            if (rp == std::string::npos) continue;
            ProcRow p{.pid = static_cast<pid_t>(std::stoi(name))};
            int pp = 0;
            char state = 0;
            if (std::sscanf(s.c_str() + rp + 1, " %c %d", &state, &pp) != 2) continue;
            p.ppid = static_cast<pid_t>(pp);
            std::ifstream f(e.path() / "cmdline", std::ios::binary);
            p.cmd.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            r.push_back(std::move(p));
        } catch (const std::exception&) {
            continue;
        }
    }
    return r;
}

/// ssh's "Master running (pid=N)" for the shared connection to `dest`, under `home`
pid_t master_pid(const std::string& home, const std::string& dest) {
    const auto r = proc::run({"ssh", "-o", "ControlPath=" + home + "/.cache/hand/ssh/%C", "-O", "check", dest}, {}, 5000);
    const auto at = r.err.find("pid=");
    return at == std::string::npos ? 0 : static_cast<pid_t>(std::atoi(r.err.c_str() + at + 4));
}

std::string screen_of(const hand::Session& se) {
    std::string s;
    for (const auto& l : se.term->snapshot().lines) {
        for (const auto& c : l.cells) s += c.text;
        s += '\n';
    }
    return s;
}

}  // namespace
#endif

void ssh_live([[maybe_unused]] Runtime& rt, Vec2 /*size*/, [[maybe_unused]] Check& ok) {
    const char* want = std::getenv("HAND_LIVE_SSH");
    if (want == nullptr || *want == '\0') return;   // no machine to talk to: nothing to say
#if !MAYAG_OS_LINUX
    ok(true, "ssh live: Linux only (it finds its own ssh in /proc)");
#else
    using A = hand::App;
    using E = mayag::Edit<A::Model>;
    using K = mayag::Key;
    using S = ext::PlaceInfo::State;
    const std::string dest = want;
    const Mods cs{.shift = true, .ctrl = true};

    // This suite connects to `dest` as a user would, and a connect takes the tabs its
    // keeper holds ("tabs you left come with you") -- which the suite then closes. The
    // tabs already there are somebody's work: every link this makes is to a keeper of
    // its own there (HAND_KEEP_THERE, keep::ssh_recipe), which starts with none.
    const std::string there_dir = "/tmp/hand-live-keep-" + std::to_string(self_pid()), there_addr = there_dir + "/keep.sock";
    // (through sh, whatever the login shell there is: fish reads no `A=b; command`)
    const auto in_sh = [](const std::string& cmd) {
        std::string q = "sh -c '";
        for (const char c : cmd) {
            if (c == '\'') q += "'\\''";
            else q += c;
        }
        return q + "'";
    };
    const auto there_sh = [&](const std::string& cmd) {
        return proc::run({"ssh", "-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", dest, in_sh("PATH=\"$PATH:$HOME/.local/bin:$HOME/bin\"; " + cmd)}, {}, 20000);
    };
    if (const auto made = there_sh("mkdir -m 700 " + there_dir); made.code != 0) {
        ok(false, "ssh live: not run: no folder could be made on " + dest + " (" + made.err + ")");
        return;
    }
    (void)::setenv("HAND_KEEP_THERE", there_addr.c_str(), 1);

    // HOME at a scratch folder: the shared ssh connections this makes (and
    // kills) are under it, never the ones the user's own hand window holds.
    // ssh finds its keys and config by the passwd entry, not $HOME.
    const std::string home0 = std::getenv("HOME") != nullptr ? std::getenv("HOME") : "";
    const std::string scratch = (fs::temp_directory_path() / ("hand-live-" + std::to_string(self_pid()))).string();
    fs::create_directories(scratch + "/home");
    fs::create_directories(scratch + "/conf");
    (void)::setenv("HOME", (scratch + "/home").c_str(), 1);
    const std::string home = scratch + "/home";

    // ═══ the window ══════════════════════════════════════════════════════════
    {
        hand::Host h0;
        h0.alias = h0.hostname = dest;
        hand::hosts_record_use(hand::HostSources{.store = scratch + "/conf/hosts.vibe"}, h0, 1000);
        const hand::Config cfg0 = rt.model().cfg;
        const auto env0 = rt.model().env;
        rt.send(A::Msg{E{[&](A::Model& mm) {
            mm.cfg.demo = false;
            mm.cfg.tabs_keep = false;
            mm.cfg.ssh_multiplex = true;
            mm.cfg.ssh_reconnect = true;
            mm.cfg.ssh_follow = true;
            mm.cfg.shell_cli.clear();
            mm.cfg.shell_args.clear();
            mm.env.keeper = false;
            mm.env.config_path = scratch + "/conf/hand.vibe";
            mm.env.home = home0;   // ~/.ssh/config, read as the hosts page would
        }}});
        const auto pump_until = [&](int ms, const std::function<bool()>& done) {
            const auto end = Clock::now() + std::chrono::milliseconds(ms);
            do {
                rt.settle([](const auto&) { return false; }, std::chrono::milliseconds(20));
                rt.tick();
                if (done()) return true;
            } while (Clock::now() < end);
            return false;
        };
        const auto type = [&](const std::string& s) { rt.send(A::Msg{E{[s](A::Model& mm) { mm.tab().input += s; }}}); };
        const auto shows = [&](const std::string& s) { return screen_of(rt.model().tab()).find(s) != std::string::npos; };
        const auto dump = [&] { std::printf("    (screen:\n%s)\n", screen_of(rt.model().tab()).c_str()); };
        // a command typed at a person's pace: over a link with a round trip to feel, each key is drawn as it is typed (hand/app/ahead.hpp)
        const auto ahead_of_echo = [&](const std::string& where) {
            const auto line = [&] {   // the cursor's row as it is drawn, up to the cursor
                const auto& g = hand::view::screen_grid(rt.model(), rt.model().tab());
                std::string s;
                const auto& cells = g.lines[static_cast<std::size_t>(g.cursor_row)].cells;
                for (int i = 0; i < g.cursor_col; ++i) s += cells[static_cast<std::size_t>(i)].text;
                return s;
            };
            const auto wait = [&](int ms) { (void)pump_until(ms, [] { return false; }); };
            const int trip = hand::detail::trip_of(rt.model(), rt.model().tab());
            wait(3 * trip + 200);
            const std::string prompt = line(), command = "echo AHEAD_$(expr 5 + 6) of its echo";
            std::string typed, seen;   // of each key: drawn at once, or not
            int wrong = 0;
            for (const char c : command) {
                rt.type(std::string(1, c));
                typed += c;
                const bool drawn = line() == prompt + typed;
                seen += drawn ? '#' : '.';
                wait(60);
                wrong += drawn && line() != prompt + typed ? 1 : 0;
            }
            // (those typed before the line's first echo wait for it: a packet lost there costs a few more)
            const auto first = seen.find('#');
            ok(trip < hand::ahead::Ahead::kNear || (first < seen.size() / 2 && seen.find('.', first) == std::string::npos && wrong == 0),
               where + ": what is typed is on the screen before its echo is");
            std::printf("    (%s: keys drawn at once, %d of them gone again; a round trip is %d ms)\n", seen.c_str(), wrong, trip);
            wait(3 * trip + 200);
            ok(line() == prompt + command && !hand::detail::typed_ahead(rt.model(), rt.model().tab()), where + ": ...and the echo says the same");
            rt.press_key(K::enter);
            ok(pump_until(8000, [&] { return shows("AHEAD_11 of its echo"); }), where + ": ...as does the shell that runs it");
        };

        // the hosts page: the book from hosts.vibe, the host probed
        const std::size_t tabs0 = rt.model().tab_count();
        rt.press_key(K::h, cs);
        const bool listed = pump_until(5000, [&] { return rt.model().ssh.book.find(dest) != nullptr; });
        rt.type("/" + dest);
        const auto t_probe = Clock::now();
        const bool probed = pump_until(25000, [&] {
            const auto l = rt.model().ssh.manager.links.find(dest);
            return l != rt.model().ssh.manager.links.end() && (l->second.state == dsl::SshHost::Link::up || l->second.state == dsl::SshHost::Link::down);
        });
        const auto& links = rt.model().ssh.manager.links;
        const auto lk = links.find(dest);
        const bool up = probed && lk->second.state == dsl::SshHost::Link::up;
        ok(listed && up && lk->second.rtt_ms >= 0, "live: the hosts page lists " + dest + " and its probe finds it up, with a round trip");
        if (lk != links.end()) std::printf("    (probe: %s, %d ms round trip, %lld ms with the login)\n", up ? "up" : lk->second.error.c_str(), lk->second.rtt_ms, ms_since(t_probe));
        const pid_t master = master_pid(home, dest);
        ok(master > 0, "live: ...and left a shared connection up (under this run's HOME)");

        // connect: a new tab, the far shell answers
        const auto t_conn = Clock::now();
        rt.press_key(K::enter);
        const bool answered = pump_until(15000, [&] { return rt.model().tab().remote && rt.model().tab().link.answered; });
        const SessionId sid = rt.model().tab().sid;
        ok(answered && rt.model().tab().remote->alias == dest && rt.model().tab_count() == tabs0 + 2,
           "live: enter connects in a new tab and the far side answers");
        if (answered) std::printf("    (first bytes after %lld ms, over the shared connection)\n", ms_since(t_conn));
        type("echo LIVE_$(expr 6 \\* 7) R=$(uname -n)=\r");
        const bool echoed = pump_until(8000, [&] { return shows("LIVE_42"); });
        const std::string scr = screen_of(rt.model().tab());
        std::string far;
        if (const auto r = scr.rfind("R="); r != std::string::npos && scr.find("=", r + 2) != std::string::npos)
            far = scr.substr(r + 2, scr.find('=', r + 2) - r - 2);
        ok(echoed && !far.empty() && far != rt.model().env.host_name && far.find('$') == std::string::npos,
           "live: typing runs on the far machine (" + far + "), its answer on the screen");
        if (!echoed) dump();
        else ahead_of_echo("live");

        // its folder (OSC 7, as a far shell with integration says it) titles the tab
        type("cd /tmp && printf '\\033]7;file://%s%s\\033\\\\' \"$(uname -n)\" \"$PWD\"\r");
        const bool cwd = pump_until(5000, [&] { return hand::detail::remote_cwd(rt.model(), rt.model().tab()) == "/tmp"; });
        const auto ti = hand::view::tab_info(rt.model(), rt.model().active());
        // (where: user@host -- for an alias of ~/.ssh/config, the HostName it stands for)
        const auto& far_host = rt.model().tab().remote;
        const bool says_where = ti.host.find(dest) != std::string::npos ||
                                (far_host && !far_host->hostname.empty() && ti.host.find(far_host->hostname) != std::string::npos);
        ok(cwd && ti.process == "ssh" && says_where, "live: the far shell's folder is the tab's, and the tab says where it is (" + ti.host + ")");
        if (!cwd) std::printf("    (remote_cwd '%s', title '%s', host '%s')\n", hand::detail::remote_cwd(rt.model(), rt.model().tab()).c_str(), ti.title.c_str(), ti.host.c_str());

        // the size reaches the far pty
        {
            const int c = rt.model().tab().term->cols(), r = rt.model().tab().term->rows();
            type("echo SZ=$(stty size)=\r");
            const std::string sz = "SZ=" + std::to_string(r) + " " + std::to_string(c) + "=";
            ok(pump_until(5000, [&] { return shows(sz); }), "live: the far pty is the tab's size (" + std::to_string(c) + "x" + std::to_string(r) + ")");
        }
        {   // a program there reads the clipboard (xibe's ctrl+v over ssh): OSC 52 and OSC 5522, after a paste key
            rt.window().set_clipboard_data({{"image/png", std::string("\x89PNG", 4) + std::string(9000, 'q')}, {"text/plain", "hand-live-clip"}});
            const auto ask_far = [&](const std::string& osc, const std::string& mark) {
                // raw and silent while it waits (a second of quiet ends it), then the reply one field a line, ESC/BEL out
                rt.send(A::Msg{E{[](A::Model& mm) { mm.tab().paste_key_ms = mm.wall_ms; }}});
                // (no `r=...` and no `\\` in quotes: the shell there may be fish, which reads neither as sh does)
                type("printf '%s\\n' \"$(stty raw -echo min 0 time 10; printf '" + osc + "' >/dev/tty; cat; stty sane)\" | tr -d '\\033\\007' | head -c 400 | tr '\\134;' '\\n\\n'; echo; echo " + mark + "$(expr 1 + 1)\r");
                return pump_until(8000, [&] { return shows(mark + "2"); });   // the output's, not the typed line's
            };
            const bool r52 = ask_far("\\033]52;c;?\\007", "CLIP52") && shows("aGFuZC1saXZlLWNsaXA=");
            ok(r52 && !rt.model().dialog.ask, "live: OSC 52 from the far side, right after a paste key: it gets the clipboard's text");
            if (!r52) dump();
            const bool r5522 = ask_far("\\033]5522;type=read;aW1hZ2UvcG5nIHRleHQvcGxhaW4=\\033\\\\", "CLIP5522") &&
                               shows("type=read:status=OK") && shows("status=DATA:mime=aW1hZ2UvcG5n") && shows("iVBOR");
            ok(r5522, "live: OSC 5522 from the far side: the image (and the text), as xibe asks for them");
            if (!r5522) dump();
            rt.send(A::Msg{E{[](A::Model& mm) { mm.tab().paste_key_ms = -1; }}});
            type("clear\r");
        }

        // ctrl+shift+t: another shell there, in that folder; exit closes it
        rt.press_key(K::t, cs);
        const bool t2 = pump_until(15000, [&] { return rt.model().tab().sid != sid && rt.model().tab().remote && rt.model().tab().link.answered; });
        type("echo P=$(pwd)=\r");
        const bool there = t2 && pump_until(8000, [&] { return shows("P=/tmp="); });
        ok(there, "live: ctrl+shift+t on it: another shell on that machine, in /tmp");
        if (t2 && !there) dump();
        const SessionId sid2 = rt.model().tab().sid;
        type("exit\r");
        ok(pump_until(8000, [&] { return !rt.model().session(sid2); }), "live: exit there closes that tab (a clean logout)");
        for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
            if (rt.model().at(i).sid == sid) rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
        rt.tick();

        // a split: another shell there, beside it
        rt.send(A::Msg{A::SplitPane{true}});
        const bool sp = pump_until(15000, [&] { return rt.model().split() && rt.model().tab().sid != sid && rt.model().tab().remote && rt.model().tab().link.answered; });
        type("echo SPLIT_$(expr 5 \\* 5) P=$(pwd)=\r");
        ok(sp && pump_until(8000, [&] { return shows("SPLIT_25") && shows("P=/tmp="); }), "live: a split of it: a shell there, in /tmp, beside it");
        const SessionId sid3 = rt.model().tab().sid;
        type("exit\r");
        ok(pump_until(8000, [&] { return !rt.model().session(sid3); }), "live: ...exit closes the pane");
        rt.tick();

        // the connection dies (the shared one, as a network would): the tab
        // stays with its screen, and reconnects by itself
        type("echo BEFORE_$(expr 7 \\* 7)\r");
        (void)pump_until(5000, [&] { return shows("BEFORE_49"); });
        if (master > 0) (void)::kill(master, SIGKILL);
        const auto t_drop = Clock::now();
        const bool dropped = pump_until(10000, [&] { return rt.model().tab().link.dropped || rt.model().tab().link.attempts > 0 || !rt.model().tab().link.answered; });
        ok(dropped && rt.model().tab().sid == sid && shows("BEFORE_49"), "live: the shared connection killed: the tab stays, its screen kept");
        if (dropped) std::printf("    (noticed after %lld ms)\n", ms_since(t_drop));
        else std::printf("    (link: dropped %d answered %d attempts %d)\n", rt.model().tab().link.dropped, rt.model().tab().link.answered, rt.model().tab().link.attempts);
        const bool back = pump_until(20000, [&] { return !rt.model().tab().link.dropped && rt.model().tab().link.answered && rt.model().tab().sid == sid; });
        type("echo AGAIN_$(expr 8 \\* 8)\r");
        const bool again = back && pump_until(8000, [&] { return shows("AGAIN_64"); });
        ok(again, "live: ...and reconnects by itself, in the same tab, and types again");
        if (back) std::printf("    (back %lld ms after the kill)\n", ms_since(t_drop));
        if (!again) {
            const auto& lk2 = rt.model().tab().link;
            std::printf("    (link: dropped %d answered %d launched %d attempts %d retry_at %.2f now %.2f pty %d launch %d)\n", lk2.dropped, lk2.answered,
                        lk2.launched, lk2.attempts, lk2.retry_at, hand::detail::link_clock(rt.model()), rt.model().tab().pty ? 1 : 0, rt.model().tab().launch ? 1 : 0);
            dump();
        }

        // a tunnel: L<port> -> the far machine's own sshd, bytes through it
        {
            int port = 0;
            for (int p = 41000 + self_pid() % 1000; p < 42999 && port == 0; ++p) {
                bool known = true;
                const auto ls = proc::tcp_listeners(&known);
                if (std::ranges::none_of(ls, [&](const auto& l) { return l.port == p; })) port = p;
            }
            hand::Host th = h0;
            th.alias = "live-tunnel";
            th.source = hand::HostSource::saved;   // not in ~/.ssh/config: ssh is given its address
            th.forwards = {"L" + std::to_string(port) + ":127.0.0.1:22"};
            rt.send(A::Msg{E{[th](A::Model& mm) { mm.ssh.book.hosts.push_back(th); }}});
            rt.send(A::Msg{A::ConnectHost{th}});
            const bool tup = pump_until(15000, [&] { return rt.model().tab().remote && rt.model().tab().remote->alias == "live-tunnel" && rt.model().tab().link.answered; });
            const SessionId ts = rt.model().tab().sid;
            std::string banner;
            for (int i = 0; i < 20 && banner.find("SSH-") == std::string::npos; ++i) {
                (void)pump_until(150, [] { return false; });
                const auto r = proc::run({"bash", "-c", "exec 3<>/dev/tcp/127.0.0.1/" + std::to_string(port) + "; head -c 8 <&3"}, {}, 3000);
                banner = r.out;
            }
            ok(tup && banner.rfind("SSH-", 0) == 0, "live: a tunnel (L" + std::to_string(port) + " -> its sshd) carries bytes: '" + banner.substr(0, 7) + "'");
            if (!tup || banner.empty()) {
                std::printf("    (tunnel tab up %d)\n", tup ? 1 : 0);
                dump();
            }
            for (std::size_t i = 0; i < rt.model().tab_count(); ++i)   // the hosts page: where tunnels show
                if (rt.model().at(i).hosts) rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
            rt.send(A::Msg{A::TunnelProbe{}});
            const bool shown = pump_until(5000, [&] {
                for (const auto& r : hand::detail::host_rows(rt.model()))
                    if (r.alias == "live-tunnel") return !r.tunnel.empty() && r.tunnel[0] == dsl::SshHost::Tunnel::up;
                return false;
            });
            ok(shown, "live: ...and the hosts page shows that tunnel up");
            if (!shown)
                for (const auto& r : hand::detail::host_rows(rt.model()))
                    if (r.alias == "live-tunnel")
                        std::printf("    (page open %d, ports known %d, connected %d, tunnel %d '%s')\n", rt.model().ssh.manager.open ? 1 : 0,
                                    rt.model().ssh.manager.ports_known ? 1 : 0, r.connected ? 1 : 0, r.tunnel.empty() ? -1 : static_cast<int>(r.tunnel[0]),
                                    r.tunnel_note.empty() ? "" : r.tunnel_note[0].c_str());
            for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                if (rt.model().at(i).sid == ts) rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
            type("exit\r");
            (void)pump_until(8000, [&] { return !rt.model().session(ts); });
        }

        // done: log out, close the hosts tab, put the shared connection away
        for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
            if (rt.model().at(i).sid == sid) rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
        type("exit\r");
        (void)pump_until(8000, [&] { return !rt.model().session(sid); });
        for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
            if (rt.model().at(i).hosts) {
                rt.send(A::Msg{A::CloseTab{hand::TabIndex{i}, hand::Confirm::given}});
                break;
            }
        // (every one: opening the page probed whichever host it started on, too)
        {
            std::error_code dec;
            for (const auto& e : fs::directory_iterator(home + "/.cache/hand/ssh", dec))
                (void)proc::run({"ssh", "-o", "ControlPath=" + e.path().string(), "-O", "exit", "x"}, {}, 5000);
        }
        rt.send(A::Msg{E{[cfg0, env0](A::Model& mm) { mm.cfg = cfg0; mm.env = env0; }}});
        rt.tick();
        ok(rt.model().tab_count() == tabs0, "live: every tab it opened is closed again");

        // ── ssh.keep_there: the tab runs in the host's keeper, and outlives ours ──
        {
            const std::string kaddr = ipc::keep_address("keep-test-live-app-" + std::to_string(self_pid()));
            rt.send(A::Msg{E{[&](A::Model& mm) {
                mm.cfg.demo = false;
                mm.cfg.tabs_keep = true;
                mm.cfg.ssh_keep_there = true;
                mm.cfg.ssh_follow = true;
                mm.cfg.shell_cli.clear();
                mm.cfg.shell_args.clear();
                mm.env.keeper = true;
                mm.env.keep_address = kaddr;
                mm.env.config_path = scratch + "/conf/hand.vibe";
                mm.env.home = home0;
                mm.ssh.not_there.clear();
            }}});
            const auto at_place = [&] {
                std::vector<SessionId> r;
                for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                    if (rt.model().at(i).place == dest && rt.model().at(i).pty) r.push_back(rt.model().at(i).sid);
                return r;
            };
            {   // the tabs page links it first: its keeper reached, its tabs listed, no tab opened
                rt.send(A::Msg{E{[h0](A::Model& mm) {
                    if (mm.ssh.book.find(h0.alias) == nullptr) mm.ssh.book.hosts.push_back(h0);
                }}});
                const std::size_t tabs_was = rt.model().tab_count();
                const auto t_l = Clock::now();
                rt.send(A::Msg{A::LinkPlace{h0.alias}});
                const bool asked = rt.model().ssh.linking.contains(h0.alias);
                const bool linked = pump_until(25000, [&] { return !rt.model().ssh.linking.contains(h0.alias); }) && !rt.model().ssh.not_there.contains(h0.alias);
                const auto st = keep::status(kaddr);
                const bool placed = st && std::ranges::any_of(st->places, [&](const auto& p) { return p.name == h0.alias && p.state == 1; });
                ok(asked && linked && placed && rt.model().tab_count() == tabs_was, "keep there: the tabs page links " + dest + ": its keeper reached, no tab opened");
                std::printf("    (linked in %lld ms)\n", ms_since(t_l));
            }
            // tabs that already run on another machine and no window shows (a window there left
            // them, or `hand keep --open`): a window made for that machine has them all by itself,
            // the tabs page opens one (enter) or the rest (shift+enter), and each is a tab like any
            // other. In a keeper of its own there: nothing of the user's is touched.
            {
                const std::string me = std::to_string(self_pid());
                const std::string fdir = "/tmp/hand-live-far-" + me, faddr = fdir + "/keep.sock", box = "farlive";
                const std::string path = "PATH=\"$PATH:$HOME/.local/bin:$HOME/bin\"; ";
                const auto far_sh = [&](const std::string& cmd) { return proc::run({"ssh", "-T", dest, in_sh(path + cmd)}, {}, 20000); };
                bool made = true;
                for (const char* sub : {"one", "two", "three"})
                    made = made && far_sh("mkdir -p " + fdir + "/" + sub + " && cd " + fdir + "/" + sub + " && hand keep --address " + faddr +
                                          " --open -- sh -c 'echo FAR_" + sub + "_$(expr 6 \\* 7); exec sh'").code == 0;
                std::string why;
                const auto t_r = Clock::now();
                const bool reached = made && kept::reach(box, {"ssh", "-T", dest, in_sh(path + "exec hand keep --stdio --address " + faddr)},
                                                         kept::Want{.address = kaddr}, &why, 20000);
                if (!reached) std::printf("    (far tabs made %d; reach: %s)\n", made, why.c_str());
                using W = hand::detail::TabRow::Where;
                const auto far_rows = [&] {
                    std::vector<hand::detail::TabRow> r;
                    for (const auto& row : hand::detail::tab_rows(rt.model()))
                        if (row.machine == box) r.push_back(row);
                    return r;
                };
                const auto here = [&] {   // its tabs this window shows
                    std::vector<SessionId> r;
                    for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                        if (rt.model().at(i).place == box && rt.model().at(i).pty) r.push_back(rt.model().at(i).sid);
                    return r;
                };
                const auto put_away = [&] {
                    for (const SessionId s : here()) rt.send(A::Msg{A::PutAway{s}});
                    return pump_until(8000, [&] { return here().empty(); });
                };
                const auto all_behind = [&] {   // (the page is open: its keeper's listing is followed)
                    return pump_until(8000, [&] {
                        const auto rows = far_rows();
                        return rows.size() == 3 && std::ranges::all_of(rows, [](const auto& r) { return r.where == W::background; });
                    });
                };
                // a window opened for it (hand --tabs-of): as that window starts -- one tab that
                // runs nothing yet, which makes way (a second one here stays: the window's own)
                rt.send(A::Msg{E{[](A::Model& mm) { mm.cfg.demo = true; }}});
                rt.send(A::Msg{A::NewTab{}});
                rt.send(A::Msg{E{[](A::Model& mm) { mm.cfg.demo = false; }}});
                const std::size_t tabs_was = rt.model().tab_count() - 1;
                const SessionId started = rt.model().at(0).sid;
                const bool home_free = !rt.model().at(0).pty && !rt.model().at(0).launch;
                const auto t_g = Clock::now();
                rt.send(A::Msg{E{[box](A::Model& mm) {
                    mm.ssh.gather = box;
                    hand::Launch l;
                    l.keep = true;
                    mm.first_launch = l;
                }}});
                const bool gathered = reached && pump_until(15000, [&] { return here().size() == 3; });
                const bool as_window = rt.model().ssh.gather.empty() && !rt.model().first_launch && rt.model().tab_count() == tabs_was + 3 && rt.model().tab().place == box &&
                                       home_free && !rt.model().tab_of(started);
                ok(gathered && as_window, "tabs there: a window made for a machine (hand --tabs-of) has every tab that runs there, by itself; the tab it started with makes way");
                if (gathered && !as_window) std::printf("    (gather '%s', first launch %d, tabs %zu was %zu, in front '%s', home free %d, still here %d)\n", rt.model().ssh.gather.c_str(), rt.model().first_launch.has_value(), rt.model().tab_count(), tabs_was, rt.model().tab().place.c_str(), home_free, rt.model().tab_of(started).has_value());
                if (gathered) std::printf("    (reached in %lld ms, its 3 tabs here %lld ms after the window asked)\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(t_g - t_r).count()), ms_since(t_g));
                else std::printf("    (here %zu, rows %zu, gather '%s', tabs %zu was %zu)\n", here().size(), far_rows().size(), rt.model().ssh.gather.c_str(), rt.model().tab_count(), tabs_was);
                rt.send(A::Msg{E{[](A::Model& mm) { mm.ssh.gather.clear(); mm.first_launch.reset(); }}});
                // one of them: its screen as it was, typing, its size, where it is
                const bool screen = gathered && pump_until(8000, [&] { return shows("FAR_") && shows("_42"); });
                type("echo T=$(expr 40 + 2)= S=$(stty size)= D=$(basename $PWD)=\r");
                const hand::Session& ft = rt.model().tab();
                const std::string size_there = "S=" + std::to_string(ft.term->rows()) + " " + std::to_string(ft.term->cols()) + "=";
                const bool typed = screen && pump_until(8000, [&] { return shows("T=42="); });
                ok(typed && shows(size_there), "tabs there: ...each with its screen as it was; keys reach its program, and it is this window's size there");
                if (!typed || !shows(size_there)) dump();
                const std::string folder = shows("D=one=") ? "one" : shows("D=two=") ? "two" : "three";
                const auto name_now = [&] { return hand::view::tab_info(rt.model(), rt.model().active()).title; };
                ok(typed && rt.model().tab().kept && name_now().find(folder) != std::string::npos,
                   "tabs there: ...and it is named for its folder there, like a tab of this computer");
                if (typed) std::printf("    (title '%s', folder there %s, its folder as this window has it '%s')\n", name_now().c_str(), folder.c_str(), hand::detail::remote_cwd(rt.model(), rt.model().tab()).c_str());
                // put away, they are the page's: by folder, in the background there
                const bool away = gathered && put_away();
                rt.press_key(K::l, cs);
                rt.type(box);
                rt.tick();
                const bool behind = away && all_behind();
                ok(behind && rt.model().tab().tabs_page, "tabs there: put away, the tabs page lists them: in the background there");
                if (!behind) std::printf("    (away %d, rows %zu, here %zu)\n", away, far_rows().size(), here().size());
                {   // the selected one's screen, live, in the page: looked at through both keepers, not taken
                    const auto sel_row = [&] {
                        const auto rows = hand::detail::tab_rows(rt.model());
                        return rows.empty() ? hand::detail::TabRow{} : rows[static_cast<std::size_t>(std::clamp(rt.model().ssh.tabs_page.sel, 0, static_cast<int>(rows.size()) - 1))];
                    };
                    const auto sel_look = [&]() -> const hand::SshModel::TabsPage::Look* {
                        const auto r = sel_row();
                        for (const auto& k : rt.model().ssh.tabs_page.looks)
                            if (k.tab == r.tab && k.address == r.address) return &k;
                        return nullptr;
                    };
                    const auto grid_text = [&] {
                        std::string t;
                        if (const auto* k = sel_look(); k != nullptr && k->grid)
                            for (const auto& line : k->grid->lines) {
                                for (const auto& cell : line.cells) t += cell.text.empty() ? std::string{" "} : cell.text;
                                t += '\n';
                            }
                        return t;
                    };
                    const auto rows0 = hand::detail::tab_rows(rt.model());
                    for (std::size_t i = 0; i < rows0.size(); ++i)
                        if (rows0[i].machine == box && rows0[i].folder == fdir + "/three") rt.send(A::Msg{A::TabsNav{.to = static_cast<int>(i)}});
                    const auto t_v = Clock::now();
                    const bool seen = behind && pump_until(8000, [&] { return grid_text().find("FAR_three_42") != std::string::npos; });
                    const long long first_ms = ms_since(t_v);
                    ok(seen && sel_row().where == W::background && here().empty(),
                       "tabs there: the selected tab's screen is in the page, from its keeper there; the tab is not taken (still in the background there)");
                    if (!seen) std::printf("    (look: %s, why '%s')\n", sel_look() == nullptr ? "none" : sel_look()->grid ? "a screen" : "no screen", sel_look() == nullptr ? "" : sel_look()->why.c_str());
                    // it prints there (typed at that machine): the preview follows by itself
                    const std::uint64_t far_id = sel_row().tab;
                    bool follows = false;
                    long long live_ms = 0;
                    {
                        Win typer = hello(kaddr);
                        typer.send(thp::Attach{.tab = thp::TabId{far_id}, .cols = 80, .rows = 24, .formats = {"vt"}});
                        const auto ready_by = Clock::now() + std::chrono::seconds(5);
                        while (Clock::now() < ready_by && typer.seen(thp::TabId{far_id}).find("FAR_three_42") == std::string::npos) typer.take_wait(20);
                        const auto t_u = Clock::now();
                        typer.send(thp::In{.tab = thp::TabId{far_id}, .data = {"echo LIVE_$(expr 20 + 3)_PREVIEW\r"}});
                        typer.take_wait(1);   // (sent)
                        follows = seen && pump_until(8000, [&] { return grid_text().find("LIVE_23_PREVIEW") != std::string::npos; });
                        live_ms = ms_since(t_u);
                        typer.send(thp::Detach{.tab = thp::TabId{far_id}});
                        typer.send(thp::Bye{});
                        typer.take_wait(50);
                    }
                    ok(follows, "tabs there: ...and it is live: what the tab prints there shows in the preview by itself");
                    if (seen) std::printf("    (first screen %lld ms after the row was chosen; a line printed there shown %lld ms after it was typed)\n", first_ms, live_ms);
                    (void)pump_until(3000, [&] { return sel_row().where == W::background; });
                }
                const auto row_of = [&](const std::string& sub) {
                    const auto rows = hand::detail::tab_rows(rt.model());
                    for (std::size_t i = 0; i < rows.size(); ++i)
                        if (rows[i].machine == box && rows[i].folder == fdir + "/" + sub) return static_cast<int>(i);
                    return -1;
                };
                const int two = row_of("two");
                const auto t_o = Clock::now();
                if (two >= 0) rt.send(A::Msg{A::TabsNav{.to = two, .go = true}});
                const bool one_here = two >= 0 && pump_until(10000, [&] { return rt.model().tab().place == box && shows("FAR_two_42"); });
                ok(one_here && here().size() == 1 && !rt.model().tab().tabs_page, "tabs there: enter on one opens it here, its screen as it was, and the page goes");
                if (one_here) std::printf("    (open %lld ms after enter)\n", ms_since(t_o));
                else std::printf("    (row %d, here %zu, rows %zu)\n", two, here().size(), far_rows().size());
                rt.press_key(K::l, cs);
                rt.type(box);
                rt.tick();
                const auto rows = hand::detail::tab_rows(rt.model());
                const auto head = std::ranges::find_if(rows, [&](const auto& r) { return r.machine == box; });
                const std::size_t head_at = static_cast<std::size_t>(head - rows.begin());
                const bool chips = head != rows.end() && rt.node_rect(dsl::part_id("tabsall", head_at)).has_value() && rt.node_rect(dsl::part_id("tabswin", head_at)).has_value();
                if (head != rows.end()) rt.send(A::Msg{A::TabsNav{.to = static_cast<int>(head - rows.begin()), .all = true}});
                const bool all_here = pump_until(10000, [&] { return here().size() == 3; });
                ok(chips && all_here && !rt.model().tab().tabs_page, "tabs there: shift+enter on its line opens the rest here (its head offers that, and a window of their own)");
                if (!chips || !all_here) std::printf("    (chips %d, here %zu)\n", chips, here().size());
                // closed here, they end there; the place is left
                for (int n = 0; n < 3; ++n)
                    for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                        if (rt.model().at(i).place == box) {
                            rt.send(A::Msg{A::CloseTab{hand::TabIndex{i}, hand::Confirm::given}});
                            rt.send(A::Msg{A::ClosedDue{rt.model().closed_serial}});
                            break;
                        }
                if (const auto pg = [&]() -> std::optional<std::size_t> {
                        for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                            if (rt.model().at(i).tabs_page) return i;
                        return std::nullopt;
                    }())
                    rt.send(A::Msg{A::CloseTab{hand::TabIndex{*pg}, hand::Confirm::given}});
                const bool ended = pump_until(10000, [&] { return far_rows().empty() && here().empty(); }) ||
                                   far_sh("hand keep --address " + faddr + " --status").out.find("tabs    0") != std::string::npos;
                ok(ended && rt.model().tab_count() == tabs_was, "tabs there: closed here, they end there");
                if (!ended) std::printf("    (rows %zu, here %zu, tabs %zu was %zu)\n", far_rows().size(), here().size(), rt.model().tab_count(), tabs_was);
                (void)proc::run({self_exe(), "keep", "--address", kaddr, "--leave", box}, {}, 5000);
                (void)far_sh("rm -rf " + fdir);
            }
            const auto t_k = Clock::now();
            rt.send(A::Msg{A::ConnectHost{h0}});
            const bool kept_there = pump_until(25000, [&] { return rt.model().tab().place == dest && rt.model().tab().pty; });
            ok(kept_there && rt.model().tab().kept && rt.model().tab().remote, "keep there: connecting opens the tab in " + dest + "'s own keeper");
            if (kept_there) std::printf("    (open there in %lld ms, the keeper reaching it first)\n", ms_since(t_k));
            else dump();
            type("cd /tmp; echo KEPT_$(expr 3 \\* 4) R=$(uname -n)=\r");
            ok(kept_there && pump_until(8000, [&] { return shows("KEPT_12") && shows("R=" + far + "="); }),
               "keep there: ...typing runs there (" + far + ")");
            if (!shows("KEPT_12")) {
                std::printf("    (tabs %zu, at %s %zu, input '%s', place news %zu)\n", rt.model().tab_count(), dest.c_str(), at_place().size(),
                            rt.model().tab().input.c_str(), rt.model().ssh.places.size());
                dump();
            }
            const auto rows = kept::list(kaddr);
            ok(std::ranges::any_of(rows, [&](const kept::Row& r) { return r.place == dest && r.shown; }), "keep there: ...this machine's keeper relays it, marked " + dest);
            // the link under it dies (wifi gone, laptop asleep): the tab says so, and comes back by itself
            {
                pid_t relay = 0;
                if (const auto st0 = keep::status(kaddr); st0 && st0->pid > 0)
                    for (const ProcRow& p : procs())
                        if (p.ppid == static_cast<pid_t>(st0->pid) && p.cmd.find("ssh") != std::string::npos && p.cmd.find("--stdio") != std::string::npos)
                            relay = p.pid;
                ok(relay > 0, "keep there: ...its link is this machine's keeper's own ssh to " + dest);
                if (relay > 0) (void)::kill(relay, SIGKILL);
                const bool down = relay > 0 && pump_until(8000, [&] { return hand::detail::place_down(rt.model(), rt.model().tab()) != nullptr; });
                ok(down && rt.node_rect(dsl::node_id("place.reconnect")).has_value(),
                   "keep there: the link killed: the tab shows it, and that it runs on there");
                const auto t_back = Clock::now();
                const bool relinked = down && pump_until(20000, [&] { return hand::detail::place_down(rt.model(), rt.model().tab()) == nullptr; });
                ok(relinked && !rt.node_rect(dsl::node_id("place.reconnect")).has_value(), "keep there: ...and back by itself, the card gone");
                if (relinked) std::printf("    (back in %lld ms)\n", ms_since(t_back));
                type("echo AFTER_$(expr 6 \\* 7)\r");
                ok(relinked && pump_until(8000, [&] { return shows("AFTER_42"); }) && shows("KEPT_12"), "keep there: ...the same shell, its screen as it was, typing works again");
                if (shows("AFTER_42")) ahead_of_echo("keep there");
            }
            // a new tab from it: there too
            rt.press_key(K::t, cs);
            const bool second = pump_until(20000, [&] { return at_place().size() == 2 && rt.model().tab().place == dest; });
            ok(second, "keep there: ctrl+shift+t on it: another tab kept there");
            if (second) {
                type("exit\r");
                (void)pump_until(8000, [&] { return at_place().size() == 1; });
            }
            // this machine restarts (its keeper and every window gone): the tab lives on there
            const auto st = keep::status(kaddr);
            if (st && st->pid > 0) (void)::kill(static_cast<pid_t>(st->pid), SIGKILL);
            (void)pump_until(8000, [&] { return at_place().empty(); });
            for (std::size_t i = 0; i < rt.model().tab_count(); ++i)   // what is left of it here: closed, as a dead window's would be
                if (rt.model().at(i).place == dest) rt.send(A::Msg{A::CloseTab{hand::TabIndex{i}, hand::Confirm::given}});
            rt.tick();
            const std::size_t before = rt.model().tab_count();
            // ...and connecting again brings it back, its screen as it was
            rt.send(A::Msg{A::ConnectHost{h0}});
            const bool resumed = pump_until(30000, [&] {
                if (at_place().empty()) return false;
                for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                    if (rt.model().at(i).place == dest && screen_of(rt.model().at(i)).find("KEPT_12") != std::string::npos) return true;
                return false;
            });
            ok(resumed && rt.model().tab_count() == before + 1 && at_place().size() == 1,
               "keep there: this machine's keeper killed; connecting again takes the tab back from " + dest + ", screen and all (no extra shell)");
            if (!resumed) std::printf("    (tabs at %s here: %zu; tabs %zu, before %zu)\n", dest.c_str(), at_place().size(), rt.model().tab_count(), before);
            // ...and it is still that shell: in /tmp, where it was left
            for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                if (rt.model().at(i).place == dest && screen_of(rt.model().at(i)).find("KEPT_12") != std::string::npos)
                    rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
            type("echo P=$(pwd)=\r");
            ok(resumed && pump_until(8000, [&] { return shows("P=/tmp="); }), "keep there: ...the same shell, still in /tmp");
            if (resumed) {   // put away: off this window, still running there; ctrl+shift+r has it back
                rt.press_key(K::d, cs);
                const bool free = at_place().empty() && pump_until(8000, [&] {
                    for (const kept::Row& r : kept::list(kaddr))
                        if (r.place == dest && !r.shown) return true;
                    return false;
                });
                ok(free, "keep there: ctrl+shift+d puts the tab away: no window shows it, it runs on at " + dest);
                rt.press_key(K::r, cs);
                const bool brought = free && pump_until(15000, [&] { return at_place().size() == 1 && rt.model().tab().place == dest && shows("P=/tmp="); });
                type("echo AWAY_$(expr 6 \\* 7)\r");
                ok(brought && pump_until(8000, [&] { return shows("AWAY_42"); }), "keep there: ...ctrl+shift+r brings it back, screen and shell as they were");
                // another computer (a second keeper here, reaching the same host) takes the tab
                const std::string oaddr = ipc::keep_address("keep-test-live-other-" + std::to_string(self_pid()));
                const auto rr = proc::run({self_exe(), "keep", "--address", oaddr, "--reach", dest}, {}, 60000);
                if (rr.code == 0) {
                    Win o = hello(oaddr);
                    const Step owait = [&] { o.take_wait(5); };
                    // ours: the only tab in the suite's keeper there
                    const auto ours = [&] {
                        const auto there = o.tabs_at(dest);
                        return there.size() == 1 ? thp::TabId{there.front().id} : thp::TabId::none;
                    };
                    (void)until(owait, {}, [&] { return ours() != thp::TabId::none; }, 10000);
                    const thp::TabId ot = ours();
                    if (ot == thp::TabId::none) {
                        std::printf("    (take back: skipped, %zu tabs at %s, not only this test's)\n", o.tabs_at(dest).size(), dest.c_str());
                    } else {
                        o.send(thp::Attach{.tab = ot, .cols = 100, .rows = 30, .formats = {"vt"}});
                        o.send(thp::In{.tab = ot, .data = {"echo OTHER_$(expr 7 \\* 6)\r"}});
                        (void)until(owait, {}, [&] { return o.seen(ot).find("OTHER_42") != std::string::npos; }, 8000);
                        const bool card = pump_until(8000, [&] {
                            return hand::detail::taken_elsewhere(rt.model(), rt.model().tab()) && rt.node_rect(dsl::node_id("place.take")).has_value();
                        });
                        ok(card, "keep there: another computer's window takes the tab: this one shows a card, take back");
                        rt.press_key(K::enter, {});
                        const bool mine = card && pump_until(8000, [&] { return !hand::detail::taken_elsewhere(rt.model(), rt.model().tab()); });
                        type("echo MINE_$(expr 7 \\* 6)\r");
                        ok(mine && pump_until(8000, [&] { return shows("MINE_42"); }) && shows("OTHER_42"),
                           "keep there: ...enter takes it back: typing works again, and what the other typed is on screen");
                        const auto gone_there = [&] {
                            const auto p = o.place(dest);
                            return p && std::ranges::find(p->elsewhere, static_cast<std::uint64_t>(ot)) != p->elsewhere.end();
                        };
                        ok(until(owait, {}, gone_there, 8000), "keep there: ...and the other computer's keeper says it went (its window shows the same card)");
                    }
                    o.send(thp::Bye{});
                    (void)o.conn.flush();
                } else {
                    ok(false, "keep there: a second keeper reaches " + dest + " (" + rr.err + ")");
                }
                if (const auto os = keep::status(oaddr); os && os->pid > 0) (void)::kill(static_cast<pid_t>(os->pid), SIGTERM);
            }
            // done: end them there, and this machine's keeper
            for (int guard = 0; guard < 6 && !at_place().empty(); ++guard) {
                const SessionId s0 = at_place().front();
                for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                    if (rt.model().at(i).sid == s0) rt.send(A::Msg{A::SelectTab{hand::TabIndex{i}}});
                type("exit\r");
                (void)pump_until(8000, [&] { return !rt.model().session(s0); });
            }
            if (const auto s2 = keep::status(kaddr); s2 && s2->pid > 0) (void)::kill(static_cast<pid_t>(s2->pid), SIGTERM);
            rt.send(A::Msg{E{[cfg0, env0](A::Model& mm) { mm.cfg = cfg0; mm.env = env0; }}});
            rt.tick();
            ok(at_place().empty() && rt.model().tab_count() == tabs0, "keep there: its tabs ended there, every tab closed here");
        }

        // ── ...and so when this machine's keeper is from an older hand ───────────
        mayag::scope([&](mayag::Nursery& n) {
            // the old keeper as it says hello: no places (x-hand-place)
            const std::string oaddr = ipc::keep_address("keep-test-live-old-" + std::to_string(self_pid()));
            ipc::Listener lis = ipc::Listener::listen(oaddr);
            const bool listening = lis.ok();
            const auto stop = mayag::CoOwned<mayag::Flag>::make();
            auto old = n.spawn([](ipc::Listener at, mayag::CoOwned<mayag::Flag> enough) {
                std::vector<ipc::Conn> cs;
                while (!enough->up()) {
                    while (auto c = at.accept()) {
                        (void)c->send_all(toe::thp::encode(toe::thp::Hello{.who = "hand (before places)"}) + toe::thp::encode(toe::thp::Tabs{}));
                        cs.push_back(std::move(*c));
                    }
                    mayag::pause_for(std::chrono::milliseconds(1));
                }
            }, std::move(lis), stop);
            rt.send(A::Msg{E{[&](A::Model& mm) {
                mm.cfg.demo = false;
                mm.cfg.tabs_keep = true;
                mm.cfg.ssh_keep_there = true;
                mm.cfg.shell_cli.clear();
                mm.cfg.shell_args.clear();
                mm.env.keeper = true;
                mm.env.keep_address = oaddr;
                mm.env.config_path = scratch + "/conf/hand.vibe";
                mm.env.home = home0;
                mm.ssh.not_there.clear();
            }}});
            const std::string next = kept::beside(oaddr);
            rt.send(A::Msg{A::ConnectHost{h0}});
            const bool kept_there = pump_until(25000, [&] { return rt.model().tab().place == dest && rt.model().tab().pty; });
            ok(listening && kept_there && rt.model().tab().kept, "keep there, behind an older keeper: still kept on " + dest + " (by a newer keeper beside it)");
            if (!kept_there) dump();
            ok(std::ranges::any_of(kept::list(next), [&](const kept::Row& r) { return r.place == dest; }),
               "keep there, behind an older keeper: ...the one beside it relays it, so the next window finds it");
            if (kept_there) {
                const SessionId s0 = rt.model().tab().sid;
                type("exit\r");
                (void)pump_until(8000, [&] { return !rt.model().session(s0); });
            }
            if (const auto s2 = keep::status(next); s2 && s2->pid > 0) (void)::kill(static_cast<pid_t>(s2->pid), SIGTERM);
            stop->raise();
            old.join();
            rt.send(A::Msg{E{[cfg0, env0](A::Model& mm) { mm.cfg = cfg0; mm.env = env0; }}});
            rt.tick();
            ok(rt.model().tab_count() == tabs0, "keep there, behind an older keeper: its tab ended there, closed here");
        });
    }

    // ═══ putting hand on a host (opt-in: it replaces the host's ~/.local/bin/hand) ═══
    if (const char* inst = std::getenv("HAND_LIVE_INSTALL"); inst != nullptr && *inst == '1') {
        hand::Host h;
        h.alias = h.hostname = dest;
        const hand::Config cfg1 = rt.model().cfg;
        rt.send(A::Msg{E{[h](A::Model& mm) {
            mm.cfg.demo = false;
            if (mm.ssh.book.find(h.alias) == nullptr) mm.ssh.book.hosts.push_back(h);
            mm.ssh.not_there[h.alias] = "hand is not installed there";
        }}});
        const auto t0 = Clock::now();
        rt.send(A::Msg{A::InstallHand{dest}});
        const auto end = Clock::now() + std::chrono::minutes(3);
        bool done = false;
        while (!done && Clock::now() < end) {
            rt.settle([](const auto&) { return false; }, std::chrono::milliseconds(50));
            rt.tick();
            done = !rt.model().ssh.installing.contains(dest);
        }
        const bool put = done && !rt.model().ssh.not_there.contains(dest);
        ok(put, "install: this hand goes on " + dest + " (same OS and CPU), and new tabs there are kept there");
        std::printf("    (%lld ms: %s)\n", ms_since(t0), rt.model().toast.card ? (rt.model().toast.card->title + " / " + rt.model().toast.card->body).c_str() : "");
        rt.send(A::Msg{E{[cfg1](A::Model& mm) { mm.cfg = cfg1; }}});
    }

    // ═══ places: THP over the real ssh ═══════════════════════════════════════
    {
        const std::string laddr = ipc::keep_address("keep-test-live-" + std::to_string(self_pid()));
        // the stock recipe, as a user would: `hand keep --reach <host>`
        const auto t_reach = Clock::now();
        const auto rr = proc::run({self_exe(), "keep", "--address", laddr, "--reach", dest}, {}, 60000);
        ok(rr.code == 0 && rr.out.find("up") != std::string::npos, "places: `hand keep --reach " + dest + "` (the stock ssh recipe) brings it up");
        std::printf("    (%lld ms: %s%s)\n", ms_since(t_reach), rr.out.c_str(), rr.code == 0 ? "" : rr.err.c_str());
        const auto st = keep::status(laddr);
        const pid_t keeper = st ? static_cast<pid_t>(st->pid) : 0;

        Win w = hello(laddr);
        const Step wait = [&] { w.take_wait(5); };
        (void)until(wait, {}, [&] { return w.place(dest).has_value() && w.last<thp::Tabs>() != nullptr; }, 5000);
        ok(w.place(dest) && w.place(dest)->state == S::up, "places: a window sees it up (" + (w.place(dest) ? w.place(dest)->who : std::string{"?"}) + ")");

        // a tab there: the far login shell
        w.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .place = dest});
        (void)until(wait, {}, [&] { return has_opened(w, 1); }, 15000);
        const thp::TabId l1 = opened(w, 1);
        ok(l1 != thp::TabId::none, "places: a tab opens there (its login shell)");
        w.send(thp::Attach{.tab = l1, .cols = 80, .rows = 24, .formats = {"vt"}});
        const auto seen_text = [&](thp::TabId t) { return text_of(w.seen(t)); };
        const auto k0 = Clock::now();
        w.send(thp::In{.tab = l1, .data = {"echo THP_$(expr 6 \\* 7) R=$(uname -n)=\r"}});
        const bool rt1 = until(wait, {}, [&] { return seen_text(l1).find("THP_42") != std::string::npos; }, 10000);
        const std::string t1 = seen_text(l1);
        const auto rp = t1.rfind("R=");
        const std::string far = rp == std::string::npos ? std::string{} : t1.substr(rp + 2, t1.find('=', rp + 2) - rp - 2);
        ok(rt1 && !far.empty() && far.find('$') == std::string::npos && far != rt.model().env.host_name,
           "places: keys go there and its answer comes back (from " + far + ")");
        if (rt1) std::printf("    (a command's answer in %lld ms)\n", ms_since(k0));
        else std::printf("    (seen:\n%s)\n", seen_text(l1).c_str());
        w.send(thp::Size{.tab = l1, .cols = 101, .rows = 31});
        w.send(thp::In{.tab = l1, .data = {"echo SZ=$(stty size)=\r"}});
        ok(until(wait, {}, [&] { return seen_text(l1).find("SZ=31 101=") != std::string::npos; }, 8000), "places: its size here is its size there (31x101)");

        // history: a second window gets all of it
        w.send(thp::In{.tab = l1, .data = {"seq 1 3000; echo SEQ_$(expr 1 + 1)\r"}});
        (void)until(wait, {}, [&] { return w.seen(l1).find("SEQ_2") != std::string::npos; }, 15000);
        {
            Win w2 = hello(laddr);
            const Step wait2 = [&] { w2.take_wait(5); };
            (void)until(wait2, {}, [&] { return w2.last<thp::Tabs>() != nullptr; }, 3000);
            w2.send(thp::Attach{.tab = l1, .cols = 101, .rows = 31, .formats = {"vt"}});
            const bool hist = until(wait2, {}, [&] {
                const std::string t = text_of(w2.seen(l1), 101, 31);
                return t.find("\n2999\n") != std::string::npos && t.find("SEQ_2") != std::string::npos;
            }, 10000);
            ok(hist, "places: a second window attaching gets its screen and history");
            w2.send(thp::Detach{.tab = l1});
            w2.send(thp::Bye{});
            (void)w2.conn.flush();
        }
        // one window shows a tab at a time (§8): the first takes it back
        w.send(thp::Attach{.tab = l1, .cols = 101, .rows = 31, .formats = {"vt"}});
        w.send(thp::In{.tab = l1, .data = {"echo BACK_$(expr 2 + 3)\r"}});
        ok(until(wait, {}, [&] { return w.seen(l1).find("BACK_5") != std::string::npos; }, 8000), "places: ...and the first window takes it back");

        // the link dies mid-command: it comes back, and what printed meanwhile arrives
        {
            const std::size_t before = w.seen(l1).size();
            w.send(thp::In{.tab = l1, .data = {"sleep 2; echo AFTER_$(expr 3 \\* 3)\r"}});
            (void)until(wait, {}, [] { return false; }, 300);
            pid_t ssh_pid = 0;
            for (const auto& p : procs())
                if (p.ppid == keeper && p.cmd.rfind("ssh", 0) == 0 && p.cmd.find(dest) != std::string::npos) ssh_pid = p.pid;
            if (ssh_pid > 0) (void)::kill(ssh_pid, SIGKILL);
            const auto t_kill = Clock::now();
            const bool down = until(wait, {}, [&] { return w.place(dest) && w.place(dest)->state != S::up; }, 5000);
            const bool back = until(wait, {}, [&] {
                return w.place(dest) && w.place(dest)->state == S::up && w.seen(l1).find("AFTER_9") != std::string::npos;
            }, 20000);
            ok(ssh_pid > 0 && down && back, "places: ssh killed mid-command: the link came back by itself, and what printed meanwhile arrived");
            std::printf("    (ssh %d killed; back and caught up %lld ms later)\n", static_cast<int>(ssh_pid), ms_since(t_kill));
            if (!back) {
                const auto pl = w.place(dest);
                std::printf("    (down %d; place %d '%s'; AFTER_9 seen %d; tail:\n%s)\n", down ? 1 : 0, pl ? static_cast<int>(pl->state) : -1,
                            pl ? pl->detail.c_str() : "", w.seen(l1).find("AFTER_9") != std::string::npos ? 1 : 0,
                            text_of(w.seen(l1), 101, 31).substr(text_of(w.seen(l1), 101, 31).size() > 400 ? text_of(w.seen(l1), 101, 31).size() - 400 : 0).c_str());
            }
            const std::string since = w.seen(l1).substr(std::min(before, w.seen(l1).size()));
            ok(back && since.find("\x1b" "c") == std::string::npos, "places: ...resumed at the byte: no reset, no redraw");
        }

        // a window takes it as the app does (handoff): a pty fd, straight through
        {
            std::string why;
            auto h = kept::attach(static_cast<std::uint64_t>(l1), 101, 31, kept::kNothing, kept::Want{.address = laddr}, &why);
            std::string seen;
            bool talked = false;
            if (h) {
                Pty p{h->pty};
                seen = p.prelude();
                p.write("echo HANDOFF_$(expr 40 + 2)\r");
                const auto end = Clock::now() + std::chrono::seconds(8);
                while (seen.find("HANDOFF_42") == std::string::npos && Clock::now() < end) {
                    std::string got;
                    if (!pty_read(p.fd(), got, 50)) break;
                    p.tee(got);
                    seen += got;
                }
                talked = seen.find("HANDOFF_42") != std::string::npos;
            }   // detached: it stays there
            ok(talked, "places: a window takes the tab (handoff) and talks to the far shell through it");
            if (!h) std::printf("    (%s)\n", why.c_str());
        }

        // a flood there, and a key's round trip, through both keepers and ssh
        {
            constexpr int kLines = 300000;
            std::string why;
            auto h = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = "seq", .args = {"1", std::to_string(kLines)}},
                                kept::Want{.address = laddr, .place = dest}, &why);
            std::size_t bytes = 0;
            bool all = false;
            const auto t0 = Clock::now();
            bool eof = false;
            std::string all_bytes;
            if (h) {
                Pty p{h->pty};
                std::string tail = p.prelude();
                all_bytes = tail;
                bytes = tail.size();
                const std::string last = std::to_string(kLines) + "\r";
                const auto end = Clock::now() + std::chrono::seconds(40);
                while (!all && Clock::now() < end) {
                    std::string got;
                    const bool alive = pty_read(p.fd(), got, 50);   // the last bytes come with the EOF
                    p.tee(got);
                    bytes += got.size();
                    all_bytes += got;
                    tail += got;
                    if (tail.size() > 64) tail.erase(0, tail.size() - 64);
                    all = tail.find(last) != std::string::npos;
                    if (!alive) { eof = true; break; }
                }
            }
            const double secs = std::chrono::duration<double>(Clock::now() - t0).count();
            ok(all, "places: a flood there (seq 1 " + std::to_string(kLines) + ") arrives whole in a window here");
            if (!all) {
                std::string esc;
                for (const char ch : all_bytes.substr(all_bytes.size() > 120 ? all_bytes.size() - 120 : 0))
                    esc += ch == '\r' ? std::string{"\\r"} : ch == '\n' ? std::string{"\\n"} : ch == '\x1b' ? std::string{"\\e"} : std::string(1, ch);
                const std::string scr = text_of(all_bytes);
                std::printf("    (eof %d, %zu bytes, prelude-reset %d, final screen has it %d; last bytes: %s)\n", eof ? 1 : 0, bytes,
                            all_bytes.find("\x1b" "c") != std::string::npos ? 1 : 0, scr.find(std::to_string(kLines)) != std::string::npos ? 1 : 0, esc.c_str());
            }
            const auto t_raw = Clock::now();
            const auto raw = proc::run({"ssh", "-T", dest, "seq", "1", std::to_string(kLines)}, {}, 30000);
            const double raw_s = std::chrono::duration<double>(Clock::now() - t_raw).count();
            std::printf("    (%.1f MB in %.0f ms through the relay; plain `ssh %s seq` %.1f MB in %.0f ms, login included)\n",
                        static_cast<double>(bytes) / 1e6, secs * 1e3, dest.c_str(), static_cast<double>(raw.out.size()) / 1e6, raw_s * 1e3);
            if (!h) std::printf("    (%s)\n", why.c_str());

            auto c = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = "cat"}, kept::Want{.address = laddr, .place = dest}, &why);
            if (c) {
                Pty p{c->pty};
                (void)p.prelude();
                std::vector<long long> us;
                for (int i = 0; i < 20; ++i) {
                    const char k = static_cast<char>('a' + i);
                    std::string echo;
                    const auto kt = Clock::now();
                    p.write(std::string(1, k));
                    while (echo.find(k) == std::string::npos && Clock::now() - kt < std::chrono::seconds(3)) {
                        std::string got;   // a slow far machine: a read that times out is not the end
                        (void)pty_read(p.fd(), got, 50);
                        p.tee(got);
                        echo += got;
                    }
                    if (echo.find(k) != std::string::npos)
                        us.push_back(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - kt).count());
                }
                std::ranges::sort(us);
                ok(us.size() == 20, "places: keys typed into a tab there echo back, every one");
                if (!us.empty()) std::printf("    (key to echo: median %lld us, worst %lld us, over 20 keys)\n", us[us.size() / 2], us.back());
                p.end();
            }

            // ── how evenly a far tab's output arrives here ──
            // A program there writes a frame number 60 times a second; here, the
            // window's end of the tab (handoff) says when each read came.
            {
                const std::string tick = "import sys,time\nt=time.monotonic()\nfor i in range(1000000):\n sys.stdout.write('%06d\\r'%i); sys.stdout.flush()\n"
                                         " t+=1/60; time.sleep(max(0,t-time.monotonic()))\n";
                const auto far_py = [&](const std::string& code) {
                    return kept::open(PtySpec{.cols = 80, .rows = 24, .shell = "python3", .args = {"-u", "-c", code}}, kept::Want{.address = laddr, .place = dest}, &why);
                };
                struct Gaps { std::vector<double> ms; std::vector<double> at; std::size_t bytes = 0; double worst_at = 0.0; double away = 0.0; };
                const auto listen = [&](Pty& p, double secs, const std::function<void(double)>& during = {}, int wait_ms = 20) {
                    Gaps g;
                    const auto t0 = Clock::now();
                    auto last = t0;
                    bool first = true;
                    for (;;) {
                        const double el = std::chrono::duration<double>(Clock::now() - t0).count();
                        if (el >= secs) break;
                        if (during) {   // (this thread reads the other tab meanwhile: that long nothing here is timed)
                            const auto d0 = Clock::now();
                            during(el);
                            g.away = std::max(g.away, std::chrono::duration<double, std::milli>(Clock::now() - d0).count());
                        }
                        std::string got;
                        if (!pty_read(p.fd(), got, wait_ms)) break;
                        if (got.empty()) continue;
                        p.tee(got);
                        const auto now = Clock::now();
                        if (!first) {
                            g.ms.push_back(std::chrono::duration<double, std::milli>(now - last).count());
                            g.at.push_back(std::chrono::duration<double>(now - t0).count());
                        }
                        first = false;
                        last = now;
                        g.bytes += got.size();
                    }
                    return g;
                };
                const auto say = [&](const char* what, const Gaps& g) {
                    if (g.ms.empty()) { std::printf("    (%s: nothing arrived)\n", what); return 1e9; }
                    std::vector<double> s = g.ms;
                    std::ranges::sort(s);
                    int late = 0;
                    std::string when;
                    for (std::size_t i = 0; i < g.ms.size(); ++i)
                        if (g.ms[i] > 34.0) {
                            ++late;
                            if (late <= 8) when += " " + std::to_string(static_cast<int>(g.ms[i])) + "ms@" + std::to_string(g.at[i]).substr(0, 5) + "s";
                        }
                    std::printf("    (%s: %zu arrivals, %zu frames; gap median %.1f, p99 %.1f, worst %.1f ms; gaps over two frames: %d%s%s)\n", what, g.ms.size() + 1,
                                g.bytes / 7, s[s.size() / 2], s[std::min(s.size() - 1, s.size() * 99 / 100)], s.back(), late, when.c_str(),
                                g.away >= 1.0 ? ("; this reader away at the other tab for " + std::to_string(static_cast<int>(g.away)) + " ms at most").c_str() : "");
                    return s.back();
                };
                auto a = far_py(tick);
                if (a) {
                    Pty p{a->pty};
                    (void)p.prelude();
                    (void)listen(p, 0.5);   // python starting
                    const double alone = say("60 Hz from there, alone", listen(p, 4.0));
                    ok(alone < 50.0, "places: a far program's 60 frames a second arrive evenly");

                    // ...while another tab there floods into a window here that reads it: numbers
                    // (a history of 10000 short lines), then lines as wide as a wide window, in
                    // colour (the same history is twenty times the bytes -- and when the flood
                    // outruns the link, the keeper there skips ahead with screens, THP §7)
                    // (HAND_LIVE_ROUNDS=N: all of it N times over, for more of a network's bad moments)
                    const int rounds = std::getenv("HAND_LIVE_ROUNDS") != nullptr ? std::clamp(std::atoi(std::getenv("HAND_LIVE_ROUNDS")), 1, 100) : 1;
                    for (int round = 0; round < 2 * rounds; ++round) {
                        const bool wide = round % 2 != 0;
                        auto f = kept::open(wide ? PtySpec{.cols = 200, .rows = 50, .shell = "sh",
                                                           .args = {"-c", "yes \"$(printf '\\033[32m%0180d\\033[0m' 7)\""}}
                                                 : PtySpec{.cols = 80, .rows = 24, .shell = "sh", .args = {"-c", "while :; do seq 1 200000; done"}},
                                            kept::Want{.address = laddr, .place = dest}, &why);
                        if (f) {
                            Pty fp{f->pty};
                            (void)fp.prelude();
                            std::size_t flooded = 0;
                            // (this one thread is the window's two readers: the flood is taken between looks at the other tab)
                            const auto drain = [&](double) {
                                for (std::size_t took = 0; took < (512u << 10);) {
                                    std::string got;
                                    if (!pty_read(fp.fd(), got, 0) || got.empty()) break;
                                    fp.tee(got);
                                    took += got.size();
                                    flooded += got.size();
                                }
                            };
                            (void)listen(p, 0.5, drain, 2);
                            const std::size_t f0 = flooded;
                            const double beside = say(wide ? "60 Hz from there, beside a flood of wide lines" : "60 Hz from there, beside a flood shown here", listen(p, 4.0, drain, 2));
                            std::printf("    (the flood meanwhile: %.1f MB/s; %zu bytes before that)\n", static_cast<double>(flooded - f0) / 4e6, f0);
                            // a key's round trip in a third tab, beside the flood
                            if (auto c2 = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = "cat"}, kept::Want{.address = laddr, .place = dest}, &why)) {
                                Pty cp{c2->pty};
                                (void)cp.prelude();
                                std::vector<long long> us;
                                for (int i = 0; i < 40; ++i) {
                                    const char k = static_cast<char>('a' + i % 26);
                                    std::string echo;
                                    const auto kt = Clock::now();
                                    cp.write(std::string(1, k));
                                    while (echo.find(k) == std::string::npos && Clock::now() - kt < std::chrono::seconds(3)) {
                                        drain(0.0);
                                        std::string got;
                                        (void)pty_read(cp.fd(), got, 1);
                                        cp.tee(got);
                                        echo += got;
                                    }
                                    if (echo.find(k) != std::string::npos) us.push_back(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - kt).count());
                                    for (const auto until_t = Clock::now() + std::chrono::milliseconds(25); Clock::now() < until_t;) {
                                        drain(0.0);
                                        std::string rest;
                                        (void)pty_read(cp.fd(), rest, 1);
                                        cp.tee(rest);
                                    }
                                }
                                std::ranges::sort(us);
                                if (!us.empty())
                                    std::printf("    (key to echo beside the flood: median %lld us, p90 %lld us, worst %lld us, %zu of 40)\n", us[us.size() / 2],
                                                us[us.size() * 9 / 10], us.back(), us.size());
                                ok(us.size() == 40 && us[us.size() * 9 / 10] < 50000,
                                   wide ? "places: ...and while it floods wide lines in colour" : "places: keys in one far tab echo promptly while another floods");
                                cp.end();
                            }
                            // ...and on: by now the keeper here has the flood on a link of its own
                            // (its second to the place), unless it was told not to (HAND_KEEP_SECOND=0)
                            {
                                const std::size_t f1 = flooded;
                                const double on = say(wide ? "60 Hz from there, 8 s more beside the wide flood" : "60 Hz from there, 8 s more beside the flood", listen(p, 8.0, drain, 2));
                                std::size_t went = 0;
                                std::ifstream log{laddr + ".log"};
                                for (std::string line; std::getline(log, line);) went += line.find("it goes by the second link") != std::string::npos ? 1 : 0;
                                std::printf("    (worst %.1f ms, the flood at %.1f MB/s; the keeper here has put a flooding tab on its second link %zu times so far)\n", on,
                                            static_cast<double>(flooded - f1) / 8e6, went);
                            }
                            fp.end();
                            ok(beside < 100.0, wide ? "places: ...and beside wide lines in colour" : "places: ...and a third tab's 60 frames a second still arrive evenly");
                        }
                    }
                    (void)listen(p, 1.0);
                    // ...through a window edge being dragged: a size 30 times a second
                    {
                        int n = 0;
                        const Gaps g = listen(p, 3.0, [&](double el) {
                            const int want = static_cast<int>(el * 30.0);
                            if (want > n && el < 2.0) { n = want; p.resize(80 + n % 40, 24 + n % 10); }
                        });
                        const double dragged = say("60 Hz from there, the window resized 30 times a second for 2 s", g);
                        std::printf("    (%zu bytes arrived for %d sizes: %.0f a size)\n", g.bytes, n, static_cast<double>(g.bytes) / std::max(n, 1));
                        ok(dragged < 150.0, "places: ...and through a resize drag");
                    }
                    // ...and over half a minute: what the keepers do by the clock (their probes, their disk)
                    if (std::getenv("HAND_LIVE_LONG") != nullptr) {
                        const double longest = say("60 Hz from there, 33 s", listen(p, 33.0));
                        ok(longest < 50.0, "places: ...and for half a minute");
                    }
                    p.end();
                } else {
                    std::printf("    (no python3 there, or: %s)\n", why.c_str());
                }
            }
            // the same round trip in a plain ssh tab, run the way hand runs one
            // (its own connection here): no keystroke-timing decoys holding keys
            {
                hand::Host plain;
                plain.alias = plain.hostname = dest;
                plain.command = "stty raw -echo; echo READY_$(expr 40 + 2); exec cat";
                const auto argv = hand::ssh_argv(plain, hand::HostBook{}, {.multiplex = false, .keepalive = false});
                Pty p{PtySpec{.cols = 80, .rows = 24, .shell = "ssh", .args = {argv.begin() + 1, argv.end()}}};
                std::string seen;
                const auto up_by = Clock::now() + std::chrono::seconds(15);
                while (seen.find("READY_42") == std::string::npos && Clock::now() < up_by)
                    if (!pty_read(p.fd(), seen, 100)) break;
                std::vector<long long> us;
                for (int i = 0; i < 20 && seen.find("READY_42") != std::string::npos; ++i) {
                    const char k = static_cast<char>('a' + i);
                    std::string echo;
                    const auto kt = Clock::now();
                    p.write(std::string(1, k));
                    while (echo.find(k) == std::string::npos && Clock::now() - kt < std::chrono::seconds(3))
                        if (!pty_read(p.fd(), echo, 50)) break;
                    if (echo.find(k) != std::string::npos)
                        us.push_back(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - kt).count());
                    // typing pace: ssh's decoys, when on, hold a key that follows another closely
                    (void)pty_read(p.fd(), echo, 30);
                }
                std::ranges::sort(us);
                ok(us.size() == 20 && us[us.size() / 2] < 8000, "ssh tab: keys echo back without ssh's 20 ms keystroke hold");
                if (!us.empty()) std::printf("    (plain ssh tab, key to echo: median %lld us, worst %lld us)\n", us[us.size() / 2], us.back());
                p.end();
            }
        }

        // ssh's password prompt, in a window (askpass), and a wrong answer
        {
            w.prompts.clear();
            w.send(ext::Reach{.name = "live-pw", .argv = keep::ssh_recipe(dest, {"-o", "PubkeyAuthentication=no", "-o", "PreferredAuthentications=password",
                                                                                 "-o", "NumberOfPasswordPrompts=1"})});
            const auto asked = [&] { return std::ranges::any_of(w.prompts, [](const ext::Prompt& p) { return p.done == 0; }); };
            const bool q = until(wait, {}, [&] { return asked() || (w.place("live-pw") && w.place("live-pw")->state == S::failed); }, 15000);
            if (q && asked()) {
                const ext::Prompt p = *std::ranges::find_if(w.prompts, [](const ext::Prompt& x) { return x.done == 0; });
                ok(p.kind == ext::Asking::secret && p.text.find("assword") != std::string::npos, "places: ssh's password prompt reaches the window, as a secret ('" + p.text + "')");
                w.send(ext::Answer{.id = p.id, .text = "not-the-password"});
                const bool refused = until(wait, {}, [&] { return w.place("live-pw") && w.place("live-pw")->state == S::failed; }, 15000);
                ok(refused && w.place("live-pw")->detail.find("denied") != std::string::npos,
                   "places: ...a wrong answer fails it in ssh's words: '" + (w.place("live-pw") ? w.place("live-pw")->detail : std::string{}) + "'");
            } else {
                ok(false, "places: ssh's password prompt reaches the window");
                if (const auto pl = w.place("live-pw")) std::printf("    (live-pw: %s)\n", pl->detail.c_str());
            }
            w.send(ext::Leave{.name = "live-pw"});
        }

        // a host key ssh has never seen: asked as a yes/no (with its
        // fingerprint), and "yes" lets it in -- what the window's sheet sends
        {
            w.prompts.clear();
            const std::string kh = scratch + "/known_hosts_new";
            w.send(ext::Reach{.name = "live-hk", .argv = keep::ssh_recipe(dest, {"-o", "UserKnownHostsFile=" + kh, "-o", "GlobalKnownHostsFile=/dev/null",
                                                                                 "-o", "StrictHostKeyChecking=ask", "-o", "ControlPath=none"})});
            const auto asked = [&] { return std::ranges::any_of(w.prompts, [](const ext::Prompt& p) { return p.done == 0; }); };
            const bool q = until(wait, {}, [&] { return asked() || (w.place("live-hk") && w.place("live-hk")->state == S::failed); }, 15000);
            if (q && asked()) {
                const ext::Prompt p = *std::ranges::find_if(w.prompts, [](const ext::Prompt& x) { return x.done == 0; });
                ok(p.kind == ext::Asking::confirm && p.text.find("fingerprint") != std::string::npos,
                   "places: a host key ssh has never seen reaches the window as a yes/no, with its fingerprint");
                w.send(ext::Answer{.id = p.id, .text = "yes"});
                const bool in = until(wait, {}, [&] { return w.place("live-hk") && w.place("live-hk")->state == S::up; }, 15000);
                ok(in, "places: ...trusted, it is up (and the key is kept for next time)");
                if (!in)
                    if (const auto pl = w.place("live-hk")) std::printf("    (live-hk: %s)\n", pl->detail.c_str());
            } else {
                ok(false, "places: a new host key reaches the window");
                if (const auto pl = w.place("live-hk")) std::printf("    (live-hk: %s)\n", pl->detail.c_str());
            }
            w.send(ext::Leave{.name = "live-hk"});
        }

        // done: end what it opened there, leave, and the far keeper has nothing of ours
        for (const auto& t : w.tabs_at(dest)) w.send(thp::End{.tab = thp::TabId{t.id}});
        const bool ended = until(wait, {}, [&] { return w.tabs_at(dest).empty(); }, 8000);
        w.send(ext::Leave{.name = dest});
        (void)until(wait, {}, [&] { return !w.place(dest); }, 5000);
        w.send(thp::Bye{});
        (void)w.conn.flush();
        ok(ended, "places: closing its tabs here ends them there");
    }

    // its keeper there, and whatever a failed check left in it
    (void)::unsetenv("HAND_KEEP_THERE");
    // (what that keeper said of its own loop and of the link, and this one of its)
    if (const auto said = there_sh("grep -h -E 'a turn of the loop|it carries' " + there_addr + ".log | cut -c21-220 | tail -n 12"); !said.out.empty())
        std::printf("    (the keeper there said:\n%s    )\n", said.out.c_str());
    (void)there_sh("p=$(hand keep --address " + there_addr + " --status 2>/dev/null | sed -n 's/^keeper  pid \\([0-9]*\\).*/\\1/p'); "
                   "[ -n \"$p\" ] && kill \"$p\"; rm -rf " + there_dir);
    (void)::setenv("HOME", home0.c_str(), 1);
    std::error_code ec;
    fs::remove_all(scratch, ec);
#endif
}

}  // namespace hand::cli::checks

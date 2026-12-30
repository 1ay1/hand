// hand::cli::checks — the keeper: tabs that go nowhere (core/keep.hpp).
//
// A real keeper, real shells on real ptys, a real local pipe -- driven in
// this process, one step at a time, with no thread: the test plays the
// window. It checks the promises a user feels:
//
//   * closing the window (the link drops, no goodbye: a crash) ends nothing;
//   * the next window finds the tab and resumes it from the exact byte, with
//     no snapshot (nothing redrawn);
//   * a window's checkpoint is what a fresh window is given;
//   * output nobody watches never stalls the shell: the keeper folds what
//     leaves its ring into its own model, and a later window still gets all
//     of it;
//   * ending a tab ends it.

#include "suites.hpp"
#include "thp_win.hpp"

#include "../../app/detail.hpp"
#include "../../core/keep_disk.hpp"
#include "../../view/view.hpp"

#include <hand/core/ipc.hpp>
#include <hand/core/keep.hpp>
#include <hand/core/keep_wire.hpp>
#include <hand/core/kept.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/pty.hpp>

#include <toe/term/pack.hpp>
#include <toe/term/update.hpp>
#include <toe/thp/thp.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace hand::cli::checks {

namespace {

namespace thp = toe::thp;

/// A test keeper's lock and log stay beside the user's own keeper once it
/// ends (its address is keep-test-NAME-PID): those of runs that are gone go.
/// A keeper such a run left still listening (it died mid-test) has its tabs
/// ended first, so it exits -- with its address gone nobody could reach it.
void sweep_test_files() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::path{ipc::keep_address("x")}.parent_path();
    if (dir.empty()) return;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator{dir, ec}) {
        const std::string n = e.path().filename().string();
        if (!n.starts_with("keep-test-")) continue;
        std::size_t sock = n.find(".sock");
        if (sock != std::string::npos && std::string_view{n}.substr(0, sock).ends_with("-next")) sock -= 5;   // kept::beside's
        if (sock == std::string::npos || sock == 0) continue;
        const std::size_t dash = n.rfind('-', sock - 1);
        if (dash == std::string::npos) continue;
        const long pid = std::strtol(n.c_str() + dash + 1, nullptr, 10);
        if (pid <= 0 || plat::pid_alive(static_cast<int>(pid))) continue;
        if (n.ends_with(".sock"))
            if (const auto rows = kept::list(e.path().string()); !rows.empty()) {
                ipc::Conn c = ipc::Conn::connect(e.path().string());
                (void)c.send_all(thp::encode(thp::Hello{.who = "hand-test sweep"}));
                for (const kept::Row& r : rows) (void)c.send_all(thp::encode(thp::End{.tab = thp::TabId{r.id}}));
            }
        fs::remove(e.path(), ec);
    }
}

/// One window's end of a link, for the test.
struct Window {
    ipc::Conn conn;
    thp::Decoder<thp::Down> in;
    std::vector<thp::Down> got;
    std::string out;   ///< every `out` byte, in order
    bool snapshot = false;
    thp::Snapshot snap;
    bool ended = false;

    template <class M>
    void send(const M& m) { (void)conn.send_all(thp::encode(m)); }
    void take() {
        std::string bytes;
        if (conn.read(bytes) > 0) in.feed(bytes);
        while (auto m = in.next()) {
            if (const auto* o = std::get_if<thp::Out>(&*m)) out += o->data.data;
            if (const auto* s = std::get_if<thp::Snapshot>(&*m)) { snapshot = true; snap = *s; }
            if (std::holds_alternative<thp::Ended>(*m)) ended = true;
            got.push_back(std::move(*m));
        }
    }
    template <class M>
    [[nodiscard]] const M* last() const {
        for (auto it = got.rbegin(); it != got.rend(); ++it)
            if (const auto* m = std::get_if<M>(&*it)) return m;
        return nullptr;
    }
};

/// Step the keeper and read the window until `done` or `ms` pass.
bool until(keep::Keeper& k, Window& w, const std::function<bool()>& done, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        (void)k.step(5);
        w.take();
        if (done()) return true;
    }
    return false;
}

Window connect(keep::Keeper& k, const std::string& addr) {
    Window w;
    w.conn = ipc::Conn::connect(addr);
    w.send(thp::Hello{.who = "hand-test", .caps = {"window=1048576"}});
    (void)until(k, w, [&] { return w.last<thp::Tabs>() != nullptr; }, 2000);
    return w;
}

/// A keeper of the test's own, beside this user's real one.
std::string address(const char* name) {
    return ipc::keep_address(std::string{"keep-test-"} + name + "-" + std::to_string(self_pid()));
}

/// hand itself is the program in the tabs (cli/fixtures.cpp): the same bytes
/// on every OS, no shell. --cat echoes what is typed; --lines N prints N
/// lines first, then does the same.
std::vector<std::string> cat() { return {self_exe(), "--cat"}; }
std::vector<std::string> lines(int n) { return {self_exe(), "--lines", std::to_string(n)}; }

}  // namespace

void keep(Runtime& rt, mayag::Vec2 /*size*/, Check& ok) {
    sweep_test_files();
    const std::string addr = address("a");
    keep::Keeper k{keep::Options{.address = addr, .linger_ms = -1}};
    ok(k.ok(), "keep: the keeper listens on a private local address");
    if (!k.ok()) return;
    ok(!keep::Keeper{keep::Options{.address = addr}}.ok(), "keep: a second keeper for the same address stands down");

    // ── a window opens a tab ──────────────────────────────────────────────
    Window a = connect(k, addr);
    const auto* hi = a.last<thp::Hello>();
    ok(hi != nullptr && hi->cap("checkpoint").has_value(), "keep: hello answered, checkpoints offered");
    a.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = cat()});
    (void)until(k, a, [&] { return a.last<thp::Opened>() != nullptr; }, 5000);
    const thp::TabId tab = a.last<thp::Opened>() ? a.last<thp::Opened>()->tab : thp::TabId::none;
    ok(tab != thp::TabId::none, "keep: open starts a program and names its tab");
    a.send(thp::Attach{.tab = tab, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}});
    a.send(thp::In{.tab = tab, .data = {"first-words\r"}});
    ok(until(k, a, [&] { return a.out.find("first-words") != std::string::npos; }, 8000) && !a.snapshot,
       "keep: a fresh tab streams from its first byte (no snapshot needed)");

    // ── the window goes away without a word (a crash, a closed window) ───
    const std::uint64_t had = a.out.size();
    a.conn = ipc::Conn{};
    for (int i = 0; i < 20; ++i) (void)k.step(5);
    ok(k.tabs() == 1 && k.links() == 0, "keep: closing the window ends nothing: the tab is still there");

    // ── the next window resumes from the exact byte ───────────────────────
    Window b = connect(k, addr);
    const auto* listed = b.last<thp::Tabs>();
    ok(listed && listed->list.size() == 1 && listed->list[0].state == thp::TabInfo::State::free && listed->list[0].at >= had,
       "keep: the next window finds the tab, free, with its output");
    b.send(thp::Attach{.tab = tab, .cols = 80, .rows = 24, .have = had, .formats = {"x-toe-pack-1"}});
    b.send(thp::In{.tab = tab, .data = {"second-words\r"}});
    ok(until(k, b, [&] { return b.out.find("second-words") != std::string::npos; }, 8000) && !b.snapshot,
       "keep: reattach with `have` resumes the byte stream -- no snapshot, nothing redrawn");

    // ── a checkpoint is what a fresh window gets ──────────────────────────
    {
        toe::term::Model m{toe::term::Config{}, toe::Extent{80, 24}};
        (void)toe::term::feed_output(m, a.out.substr(0, had) + b.out);
        const std::uint64_t at = had + b.out.size();
        const std::string packed = toe::term::pack(m);
        b.send(thp::Checkpoint{.tab = tab, .at = at, .format = "x-toe-pack-1", .data = {packed}});
        for (int i = 0; i < 10; ++i) (void)k.step(5);
        b.conn = ipc::Conn{};
        Window c = connect(k, addr);
        c.send(thp::Attach{.tab = tab, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}});
        (void)until(k, c, [&] { return c.snapshot; }, 3000);
        ok(c.snapshot && c.snap.at == at && c.snap.data.data == packed,
           "keep: a fresh window gets the latest checkpoint, at its offset");

        // ── ending a tab ends it ──────────────────────────────────────────
        c.send(thp::End{.tab = tab});
        ok(until(k, c, [&] { return c.ended; }, 5000), "keep: end ends the program, and the window hears it");
        for (int i = 0; i < 10; ++i) (void)k.step(5);
        ok(k.tabs() == 0, "keep: an ended tab is gone");
    }

    // ── nobody watching: the shell never stalls, nothing is lost ──────────
    {
        const std::string addr2 = address("b");
        // a ring far smaller than what is printed while nobody watches
        keep::Keeper small{keep::Options{.address = addr2, .ring = 4u << 10, .linger_ms = -1}};
        Window w = connect(small, addr2);
        w.send(thp::Open{.req = 2, .cols = 80, .rows = 24, .argv = lines(3000)});   // opened, never shown
        (void)until(small, w, [&] { return w.last<thp::Opened>() != nullptr; }, 5000);
        const thp::TabId t2 = w.last<thp::Opened>() ? w.last<thp::Opened>()->tab : thp::TabId::none;
        for (int i = 0; i < 400; ++i) (void)small.step(5);   // it prints all 3000 lines to nobody
        Window v = connect(small, addr2);
        v.send(thp::Attach{.tab = t2, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}});
        const bool whole = until(small, v, [&] {
            return v.snapshot && (v.snap.data.data + v.out).find("line 3000") != std::string::npos;
        }, 15000);
        ok(whole && v.snap.at > 0, "keep: 3000 lines nobody watched: the ring moved on, the keeper's own model kept them");
        if (!whole || v.snap.at == 0)
            std::printf("    (snapshot %d at %llu, %zu pack bytes, %zu out bytes, tail: %s)\n", v.snapshot ? 1 : 0,
                        static_cast<unsigned long long>(v.snap.at), v.snap.data.data.size(), v.out.size(),
                        v.out.substr(v.out.size() > 60 ? v.out.size() - 60 : 0).c_str());
        v.send(thp::End{.tab = t2});
        ok(until(small, v, [&] { return v.ended; }, 5000), "keep: ending a tab while it prints is clean");
    }

    // ── THP §5.2, §5.3, §7.1: what it took, its tty, is it there ──────────────
    {
        const std::string addr2 = address("t");
        keep::Keeper kk{keep::Options{.address = addr2, .linger_ms = -1}};
        Window w = connect(kk, addr2);
        const auto* h = w.last<thp::Hello>();
        ok(h != nullptr && h->cap("ping").has_value(), "keep: it answers ping (caps)");
        w.send(thp::Ping{.id = 77});
        ok(until(kk, w, [&] { const auto* p = w.last<thp::Pong>(); return p != nullptr && p->id == 77; }, 2000),
           "keep: ping is answered with pong, same id");
        w.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = cat()});
        (void)until(kk, w, [&] { return w.last<thp::Opened>() != nullptr; }, 5000);
        const thp::TabId tt = w.last<thp::Opened>() ? w.last<thp::Opened>()->tab : thp::TabId::none;
        w.send(thp::Attach{.tab = tt, .cols = 80, .rows = 24, .formats = {"vt"}});
        w.send(thp::In{.tab = tt, .data = {"twelve-bytes"}});
        (void)until(kk, w, [&] { return w.out.find("twelve-bytes") != std::string::npos; }, 8000);
        // --cat reads a line at a time, the tty echoing (the probe sees it within a second)
        if (std::string_view{pty_kind()} == "posix") {
            const bool cooked = until(kk, w, [&] {
                const auto* md = w.last<thp::Mode>();
                return md != nullptr && md->tab == tt && md->flags == (thp::Mode::kEcho | thp::Mode::kLines);
            }, 4000);
            ok(cooked, "keep: mode says how the tty takes keys (a line at a time, echoed)");
        } else {   // a ConPTY does not say (pty_mode: -1): past a probe, nobody was told a guess
            (void)until(kk, w, [] { return false; }, 1500);
            ok(w.last<thp::Mode>() == nullptr, "keep: a tty that does not say how it takes keys: no mode is made up");
        }
        w.conn = ipc::Conn{};
        Window x = connect(kk, addr2);
        x.send(thp::Attach{.tab = tt, .cols = 80, .rows = 24, .have = 0, .formats = {"vt"}});
        (void)until(kk, x, [&] { return !x.out.empty(); }, 5000);
        // took comes first: before any of the tab's output
        bool first = false;
        std::uint64_t upto = 0;
        for (const auto& m : x.got) {
            if (const auto* t = std::get_if<thp::Took>(&m); t && t->tab == tt) {
                first = true;
                upto = t->upto;
                break;
            }
            if (std::holds_alternative<thp::Out>(m) || std::holds_alternative<thp::Snapshot>(m)) break;
        }
        ok(first && upto == 12, "keep: a reattach is told how much input the tab took, before its output (THP took)");
        x.send(thp::End{.tab = tt});
        (void)until(kk, x, [&] { return x.ended; }, 5000);
        // a password read: a line, echo off (a POSIX tty says so; ConPTY does not)
        if (std::string_view{pty_kind()} == "posix") {
            x.send(thp::Open{.req = 2, .cols = 80, .rows = 24,
                             .argv = {"/bin/sh", "-c", "stty -echo; printf 'Secret: '; read s; stty echo; echo; echo got-$s; sleep 5"}});
            (void)until(kk, x, [&] { return x.last<thp::Opened>() != nullptr; }, 5000);
            const thp::TabId ts = x.last<thp::Opened>() ? x.last<thp::Opened>()->tab : thp::TabId::none;
            x.send(thp::Attach{.tab = ts, .cols = 80, .rows = 24, .formats = {"vt"}});
            const bool secret = until(kk, x, [&] {
                const auto* md = x.last<thp::Mode>();
                return md != nullptr && md->tab == ts && (md->flags & thp::Mode::kSecret) != 0;
            }, 5000);
            x.send(thp::In{.tab = ts, .data = {"hunter2\r"}});
            const bool read = until(kk, x, [&] { return x.out.find("got-hunter2") != std::string::npos; }, 5000);
            const bool open_again = until(kk, x, [&] {
                const auto* md = x.last<thp::Mode>();
                return md != nullptr && md->tab == ts && (md->flags & thp::Mode::kSecret) == 0;
            }, 4000);
            ok(secret && read && open_again, "keep: a password read shows as secret in mode, and stops being secret after");
            x.send(thp::End{.tab = ts});
            (void)until(kk, x, [] { return false; }, 200);
        }
    }

    // ── THP §6.1: the keeper restarts (a reboot): its tabs come back ─────────
    {
        namespace fs = std::filesystem;
        const std::string addr2 = address("d");
        const fs::path disk = fs::temp_directory_path() / ("hand-keep-disk-" + std::to_string(self_pid()));
        const fs::path folder = fs::temp_directory_path() / ("hand-keep-cwd-" + std::to_string(self_pid()));
        std::error_code ec;
        fs::remove_all(disk, ec);
        fs::create_directories(folder, ec);
        const std::string where = fs::canonical(folder, ec).string();
        const bool posix = std::string_view{pty_kind()} == "posix";
        const fs::path ran = folder / "ran";   // a line for each time the one-off command ran
        thp::TabId kept_id = thp::TabId::none, once_id = thp::TabId::none;
        {
            keep::Keeper k1{keep::Options{.address = addr2, .linger_ms = -1, .disk = disk.string()}};
            Window w = connect(k1, addr2);
            ok(w.last<thp::Hello>() && w.last<thp::Hello>()->cap("restore").has_value(), "keep/disk: a keeper with a folder says it restores (caps)");
            // its own shell (a shell is run again; another command would not be)
            w.send(thp::Open{.req = 1, .cols = 90, .rows = 20, .cwd = where, .argv = posix ? std::vector<std::string>{"/bin/sh"} : cat()});
            w.send(thp::Open{.req = 2, .cols = 80, .rows = 24, .argv = cat()});
            (void)until(k1, w, [&] { return std::ranges::count_if(w.got, [](const auto& m) { return std::holds_alternative<thp::Opened>(m); }) == 2; }, 5000);
            thp::TabId t1 = thp::TabId::none, t2 = thp::TabId::none;
            for (const auto& m : w.got)
                if (const auto* o = std::get_if<thp::Opened>(&m)) (o->req == 1 ? t1 : t2) = o->tab;
            kept_id = t1;
            if (posix) {   // as `hand -e CMD` starts it
                w.send(thp::Open{.req = 3, .cols = 90, .rows = 20, .cwd = where, .argv = {"/bin/sh", "-c", "echo x >> ran; exec sleep 600"}});
                (void)until(k1, w, [&] {
                    const auto* o = w.last<thp::Opened>();
                    if (o != nullptr && o->req == 3) once_id = o->tab;
                    return once_id != thp::TabId::none && fs::exists(ran, ec) && fs::file_size(ran, ec) > 0;
                }, 5000);
            }
            w.send(thp::Attach{.tab = t1, .cols = 90, .rows = 20, .formats = {"vt"}});
            w.send(thp::In{.tab = t1, .data = {"before-the-reboot\r"}});
            (void)until(k1, w, [&] { return w.out.find("before-the-reboot") != std::string::npos; }, 8000);
            w.send(thp::End{.tab = t2});   // closed: never comes back
            (void)until(k1, w, [&] { return k1.tabs() == 1; }, 5000);
        }   // the keeper goes (its programs with it), as at a shutdown
        ok(fs::exists(disk / "index", ec), "keep/disk: a keeper that goes leaves its tabs on disk");
        {
            keep::Keeper k2{keep::Options{.address = addr2, .linger_ms = -1, .disk = disk.string()}};
            Window w = connect(k2, addr2);
            const auto* ts = w.last<thp::Tabs>();
            ok(ts && ts->list.size() == (posix ? 2u : 1u) && ts->list[0].id == static_cast<std::uint64_t>(kept_id) &&
                   ts->list[0].state == thp::TabInfo::State::restored && ts->list[0].cols == 90,
               "keep/disk: the next keeper lists it, restored, same id and size (and not the closed one)");
            w.send(thp::Attach{.tab = kept_id, .cols = 90, .rows = 20, .formats = {"vt"}});
            const bool screen = until(k2, w, [&] { return w.snapshot; }, 5000);
            const std::string txt = screen ? w.snap.data.data : std::string{};
            ok(screen && txt.find("before-the-reboot") != std::string::npos && txt.find("restarted") != std::string::npos,
               "keep/disk: attaching it brings its screen back, with a line that says it restarted");
            // the same shell starts again, in the folder the tab was in
            if (posix) {
                w.send(thp::In{.tab = kept_id, .data = {"echo rev\"\"ived; pwd\r"}});
                const bool revived = until(k2, w, [&] {
                    return w.out.find("revived") != std::string::npos && w.out.find(where) != std::string::npos;
                }, 10000);
                ok(revived, "keep/disk: ...and a shell runs in it again, in its folder");
                if (!revived) std::printf("    (out: %s)\n", w.out.substr(0, 300).c_str());
                // the one-off command does not: a shell, below what it printed
                w.out.clear();
                const char* sh = std::getenv("SHELL");   // plain sh: the user's own may greet for seconds
                const std::string users = sh != nullptr ? sh : "";
                plat::set_env("SHELL", "/bin/sh");
                w.send(thp::Attach{.tab = once_id, .cols = 90, .rows = 20, .formats = {"vt"}});
                w.send(thp::In{.tab = once_id, .data = {"echo a\"\"shell\r"}});
                const bool shell = until(k2, w, [&] { return w.out.find("ashell") != std::string::npos; }, 10000);
                plat::set_env("SHELL", users);   // "" reads as unset (resolve_shell)
                ok(shell && fs::file_size(ran, ec) == 2, "keep/disk: a command (sh -c ...) is not run again after a restart: its tab gets a shell");
                if (!shell || fs::file_size(ran, ec) != 2)
                    std::printf("    (ran %d times; out: %s)\n", static_cast<int>(fs::file_size(ran, ec) / 2), w.out.substr(0, 600).c_str());
                w.send(thp::End{.tab = once_id});
            }
            w.send(thp::End{.tab = kept_id});
            (void)until(k2, w, [&] { return k2.tabs() == 0; }, 5000);
        }
        {
            keep::Keeper k3{keep::Options{.address = addr2, .linger_ms = -1, .disk = disk.string()}};
            Window w = connect(k3, addr2);
            ok(w.last<thp::Tabs>() && w.last<thp::Tabs>()->list.empty(), "keep/disk: a tab ended after it came back stays gone");
        }
        fs::remove_all(disk, ec);
        fs::remove_all(folder, ec);
        {   // the line that says it restarted is below what the screen had, wherever its cursor was
            namespace d = keep::disk;
            fs::create_directories(disk, ec);
            const auto today = static_cast<std::uint64_t>(std::time(nullptr));
            const d::Tab shell{.id = 3, .cols = 80, .rows = 24, .tail = "one\r\ntwo\r\nthree\r\n$ ", .saved = today, .argv = cat()};
            const d::Tab full{.id = 4, .cols = 80, .rows = 24, .tail = "uno\r\ndos\r\n\x1b[?1049h\x1b[2J\x1b[Hfull-screen", .saved = today, .argv = cat()};
            const d::Index i{.instance = "run", .next_tab = 5, .tabs = {3, 4}};
            const bool put = d::write(disk.string(), shell) && d::write(disk.string(), full) && d::write(disk.string(), i);
            keep::Keeper k4{keep::Options{.address = addr2, .linger_ms = -1, .disk = disk.string()}};
            Window w = connect(k4, addr2);
            const auto screen_of = [&](std::uint64_t id) {
                w.snapshot = false;
                w.send(thp::Attach{.tab = thp::TabId{id}, .cols = 80, .rows = 24, .formats = {"vt"}});
                return until(k4, w, [&] { return w.snapshot; }, 5000) ? w.snap.data.data : std::string{};
            };
            const auto in_order = [](const std::string& s, std::initializer_list<std::string_view> parts) {
                std::size_t at = 0;
                for (const std::string_view p : parts) {
                    at = s.find(p, at);
                    if (at == std::string::npos) return false;
                    at += p.size();
                }
                return true;
            };
            const char* sh = std::getenv("SHELL");   // (a shell starts in each as it is shown: plain sh)
            const std::string users = sh != nullptr ? sh : "";
            plat::set_env("SHELL", "/bin/sh");
            const std::string s3 = screen_of(3), s4 = screen_of(4);
            if (!users.empty()) plat::set_env("SHELL", users);
            ok(put && in_order(s3, {"one", "two", "three", "$", "restarted"}) && s3.find("computer\x1b[0m\x1b[K\r\n") != std::string::npos,
               "keep/disk: the line that says it restarted is below what the screen had: no row of it is written over, and it is one row at 80 columns");
            ok(in_order(s4, {"uno", "dos", "restarted"}) && s4.find("full-screen") == std::string::npos,
               "keep/disk: ...and of a full-screen program, below what its shell had before it (the alternate screen is left)");
            if (!in_order(s3, {"one", "two", "three", "$", "restarted"})) std::printf("    (the screen: %s)\n", s3.substr(0, 300).c_str());
            for (const std::uint64_t id : {3u, 4u}) w.send(thp::End{.tab = thp::TabId{id}});
            (void)until(k4, w, [&] { return k4.tabs() == 0; }, 5000);
        }
        fs::remove_all(disk, ec);
        if (posix) {   // a nested session: its own runtime folder, the same home
            namespace d = keep::disk;
            const std::string nest = "/tmp/some-nest/hand/keep.sock", other = "/tmp/other-nest/hand/keep.sock";
            const std::string here = d::folder_for(nest, nest);
            ok(!here.empty() && here == d::folder_for(nest, nest) && here != d::folder_for(other, other) &&
                   fs::path{here}.parent_path().filename() != "keep",
               "keep/disk: a session with a runtime folder of its own never shares the login session's tabs");
        }
        {   // a file cut short or damaged is no file: never a shorter state
            namespace d = keep::disk;
            const fs::path at = fs::temp_directory_path() / ("hand-keep-cut-" + std::to_string(self_pid()));
            fs::remove_all(at, ec);
            fs::create_directories(at, ec);
            const std::string dir = at.string();
            const auto put = [&](const char* name, std::string_view bytes) {
                std::ofstream o{at / name, std::ios::binary | std::ios::trunc};
                o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            };
            d::Tab t{.id = 7, .cols = 100, .rows = 30, .title = "kept", .cwd = "/somewhere", .pack = std::string(300, 'p'),
                     .tail = std::string(200, 't'), .argv = {"/bin/sh"}};
            d::Index i{.instance = "run", .next_tab = 8, .tabs = {7}, .layouts = {d::Layout{.who = "w", .data = "layout"}}};
            const auto same_tab = [&] {
                const auto r = d::read_tab(dir, 7);
                return r && r->cols == 100 && r->rows == 30 && r->title == t.title && r->pack == t.pack && r->tail == t.tail && r->argv == t.argv;
            };
            const auto same_index = [&] {
                const auto r = d::read_index(dir);
                return r && r->instance == i.instance && r->next_tab == 8 && r->tabs == i.tabs && r->layouts.size() == 1 && r->layouts[0].data == "layout";
            };
            ok(d::write(dir, t) && d::write(dir, i) && same_tab() && same_index(), "keep/disk: what was written reads back");
            const std::string tab_file = d::encode(t), index = d::encode(i);
            // every length: among them the fields whole and only the end gone
            bool refused = true;
            for (std::size_t n = 0; n < tab_file.size(); ++n) {
                put("7.tab", std::string_view{tab_file}.substr(0, n));
                refused = refused && !d::read_tab(dir, 7);
            }
            for (std::size_t n = 0; n < index.size(); ++n) {
                put("index", std::string_view{index}.substr(0, n));
                refused = refused && !d::read_index(dir);
            }
            ok(refused, "keep/disk: a file cut short is refused, at any length (never read as a shorter state)");
            // (4: the format, which then says 1, a file with no end)
            const auto bent = [](std::string s, std::size_t byte) {
                s[byte] = static_cast<char>(s[byte] ^ 0x03);
                return s;
            };
            refused = true;
            for (const std::size_t byte : {std::size_t{4}, tab_file.size() / 2, tab_file.size() - 1}) {
                put("7.tab", bent(tab_file, byte));
                refused = refused && !d::read_tab(dir, 7);
            }
            for (const std::size_t byte : {std::size_t{4}, index.size() / 2, index.size() - 1}) {
                put("index", bent(index, byte));
                refused = refused && !d::read_index(dir);
            }
            ok(refused, "keep/disk: a file with one byte changed is refused (the header, the middle, the end)");
            // what a keeper before the end wrote: format 1, the fields and nothing after
            t.format = 1;
            i.format = 1;
            const std::string old_tab = d::encode(t), old_index = d::encode(i);
            put("7.tab", old_tab);
            put("index", old_index);
            ok(old_tab.size() + d::kEndSize == tab_file.size() && old_index.size() + d::kEndSize == index.size() && same_tab() && same_index(),
               "keep/disk: an older keeper's files (format 1, no length or checksum) still read");
            fs::remove_all(at, ec);
        }
    }

    // ── handoff (THP §2.3): a real keeper process hands the window its pty ──
    {
        const std::string addr3 = address("h");
        const kept::Want want{.address = addr3};
        // read the window's own pty (as fx/reader.cpp does) until `what` shows
        const auto read_until = [](const Pty& p, std::string& seen, std::string_view what) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (seen.find(what) == std::string::npos && std::chrono::steady_clock::now() < end) {
                std::string got;
                const bool alive = pty_read(p.fd(), got, 50);
                p.tee(got);   // what the window reads, the keeper's ring holds
                seen += got;
                if (!alive) break;
            }
            return seen.find(what) != std::string::npos;
        };
        std::string why;
        auto t = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, want, &why);
        ok(t.has_value(), "keep: a keeper process starts and hands a new tab's pty to the window");
        if (!t) {
            std::printf("    (%s)\n", why.c_str());
            return;
        }
        const std::uint64_t id = t->tab;
        std::string seen;
        {
            Pty p{t->pty};
            seen = p.prelude();
            ok(p.ok() && p.is_kept(), "keep: ...the window's Pty over the keeper's handles");
            p.write("handed-1\r");
            ok(read_until(p, seen, "handed-1"), "keep: ...typed and read directly, no hop through the keeper");
        }   // the window goes (detach): the program stays
        const auto rows = kept::list(addr3);
        const bool free = rows.size() == 1 && rows.front().id == id && !rows.front().shown;
        ok(free && rows.front().at >= seen.size(), "keep: the window let go: the tab is free, and the ring holds what the window read");
        auto again = kept::attach(id, 80, 24, 0, want, &why);
        ok(again.has_value(), "keep: the next window takes the same tab");
        if (!again) {
            std::printf("    (%s)\n", why.c_str());
            return;
        }
        {
            Pty p{again->pty};
            std::string seen2 = p.prelude();
            ok(seen2.find("handed-1") != std::string::npos, "keep: ...its first bytes are what the last window read (the shared ring)");
            p.write("handed-2\r");
            ok(read_until(p, seen2, "handed-2"), "keep: ...and the same program answers it");
            {   // a long history's checkpoint is many times what the socket holds: a size posted behind it still arrives
                toe::term::Model long_one{toe::term::Config{}, toe::Extent{200, 50}};
                std::string lines;
                for (int i = 0; i < 40000; ++i) lines += "\x1b[3" + std::to_string(i % 8) + "mline " + std::to_string(i * 7919) + " of a long session's output, " + std::string(120, static_cast<char>('a' + i % 26)) + "\r\n";
                (void)toe::term::feed_output(long_one, lines, 0);
                std::string pack = toe::term::pack(long_one);
                const std::size_t bytes = pack.size();
                const bool sent = p.checkpoint(p.origin() + seen2.size(), std::move(pack));
                ok(sent, "keep: a checkpoint with nothing ahead of it is sent");
                p.resize(131, 41, 1310, 820);
                p.drain();   // the checkpoint's task (fx::pty_checkpoint_live)
                bool told = false;
                const auto by = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!told && std::chrono::steady_clock::now() < by) {
                    for (const kept::Row& r : kept::list(addr3)) told = told || (r.id == id && r.cols == 131 && r.rows == 41);
                    if (!told) mayag::pause_for(std::chrono::milliseconds(5));
                }
                ok(told && bytes > 600'000, "keep: a resize right behind a big checkpoint reaches the program once that is drained");
                if (!told || bytes <= 600'000) std::printf("    (told: %d; a checkpoint of %zu bytes)\n", told, bytes);
            }
            p.end();
        }   // closed, not detached: the program ends
        bool gone = false;
        for (int i = 0; i < 100 && !gone; ++i) {
            const auto r = kept::list(addr3);
            gone = std::ranges::none_of(r, [&](const kept::Row& x) { return x.id == id; });
            if (!gone) mayag::pause_for(std::chrono::milliseconds(20));
        }
        ok(gone, "keep: closing the tab ends its program in the keeper");
        {   // taken over as it prints, window after window: what one read is, byte for byte, where the next one's begins --
            // with what landed between the two (on Windows a read is under way as the keeper lets go of the pty)
            auto f = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--lines", "4000000", "0", "1"}}, want, &why);
            const std::uint64_t printing = f ? f->tab : 0;
            bool same = f.has_value();
            std::string last;   // the end of what the window before read
            std::uint64_t from = 0;
            int taken = 0;
            for (; same && taken < 6; ++taken) {
                if (taken != 0) {
                    f = kept::attach(printing, 80, 24, from, want, &why);
                    if (!f) break;
                }
                const Pty p{f->pty};   // (and lets go of it, the program printing)
                std::string now = p.prelude();
                same = taken == 0 || (p.origin() == from && now.starts_with(last));
                if (!same) std::printf("    (window %d: from %llu, asked for %llu; %zu bytes, %zu of them read before)\n", taken, static_cast<unsigned long long>(p.origin()),
                                       static_cast<unsigned long long>(from), now.size(), last.size());
                const std::size_t before = now.size();
                const auto by = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (now.size() < before + 40000 && std::chrono::steady_clock::now() < by) {
                    std::string got;
                    const bool alive = pty_read(p.fd(), got, 50);
                    p.tee(got);
                    now += got;
                    if (!alive) break;
                }
                same = same && now.size() >= before + 40000;
                last = now.substr(now.size() - std::min<std::size_t>(now.size(), 30000));
                from = p.origin() + now.size() - last.size();
                if (taken == 5) p.end();
            }
            ok(same && taken == 6, "keep: a tab taken over as it prints: each window goes on from the very byte the last one read");
        }
        if (std::filesystem::exists("/bin/sh")) {   // a command left running when the window let go: when it ends, the keeper says so
            const std::string script = "printf '\\033]2;build-it\\007\\033]133;C\\007started\\n'; sleep 1; printf '\\033]133;D;3\\007'; sleep 30";
            auto w = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = "/bin/sh", .args = {"-c", script}}, want, &why);
            std::string seen2;
            if (w) {
                Pty p{w->pty};
                seen2 = p.prelude();
                (void)read_until(p, seen2, "started");
            }   // the window goes (put away, closed) mid-command
            std::string said;
            const auto read_file = [](const std::string& path) {
                std::ifstream f(path, std::ios::binary);
                return std::string{std::istreambuf_iterator<char>{f}, std::istreambuf_iterator<char>{}};
            };
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
            while (said.find("failed (3)") == std::string::npos && std::chrono::steady_clock::now() < end) {
                said = read_file(addr3 + ".log");
                if (said.find("failed (3)") == std::string::npos) mayag::pause_for(std::chrono::milliseconds(20));
            }
            ok(w.has_value() && seen2.find("started") != std::string::npos && said.find("failed (3)") != std::string::npos &&
                   said.find("build-it") != std::string::npos,
               "keep: a command left running when the window went: its end is told on the desktop (failed (3) \u00B7 build-it)");
            if (w) {
                auto retake = kept::attach(w->tab, 80, 24, kept::kNothing, want, &why);
                if (retake) Pty{retake->pty}.end();
            }
            // a window that changed size and went without another checkpoint (it died): what it read before the
            // change was drawn for the old size, and the next window's screen is built that way -- not all of it
            // replayed at the new one
            const std::string draws = "stty -echo; echo ready; while read -r r w; do printf '\\033[%s;75H%s\\n' \"$r\" \"$w\"; done";
            auto z = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = "/bin/sh", .args = {"-c", draws}}, want, &why);
            std::string read;
            std::size_t cut = 0;
            bool told = false;
            if (z) {
                Pty p{z->pty};
                read = p.prelude();
                (void)read_until(p, read, "ready");
                p.write("1 one-x\n");
                (void)read_until(p, read, "one-x\r\n");
                cut = read.size();
                p.resize(40, 24, 0, 0);
                const auto by = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!told && std::chrono::steady_clock::now() < by) {
                    for (const kept::Row& r : kept::list(addr3)) told = told || (r.id == z->tab && r.cols == 40 && r.rows == 24);
                    if (!told) mayag::pause_for(std::chrono::milliseconds(5));
                }
                p.write("5 two-y\n");
                (void)read_until(p, read, "two-y\r\n");
            }   // gone, no checkpoint
            toe::term::Model truth{toe::term::Config{}, toe::Extent{80, 24}};
            (void)toe::term::feed_output(truth, std::string_view{read}.substr(0, cut));
            toe::term::resize(truth, toe::Extent{40, 24});
            (void)toe::term::feed_output(truth, std::string_view{read}.substr(cut));
            toe::term::Model got{toe::term::Config{}, toe::Extent{40, 24}};
            bool sized = false;
            if (auto next = z ? kept::attach(z->tab, 40, 24, kept::kNothing, want, &why) : std::nullopt) {
                Pty p{next->pty};
                sized = !next->pack.empty() && toe::term::unpack(got, next->pack) && got.screen.size() == toe::Extent{40, 24};
                (void)toe::term::feed_output(got, p.prelude());
                p.end();
            }
            const bool differs = thpw::text_of(read, 40, 24) != thpw::text_of(truth);   // (what it got before: every byte, at the new size)
            ok(told && cut > 0 && differs && sized && thpw::text_of(got) == thpw::text_of(truth),
               "keep: a window that changed size and went without a checkpoint: the next one's screen reads what came before the change at the old size");
            if (!(told && cut > 0 && differs && sized && thpw::text_of(got) == thpw::text_of(truth)))
                std::printf("    (told %d cut %zu differs %d sized %d)\n--- got\n%s--- want\n%s", told ? 1 : 0, cut, differs ? 1 : 0, sized ? 1 : 0, thpw::text_of(got).c_str(),
                            thpw::text_of(truth).c_str());
        }
    }

    // ── the app: with tabs.keep a new tab is a keeper tab, and acts as one ─────
    {
        using A = hand::App;
        const std::string addr4 = address("app");
        const auto text = [&] {
            std::string t;
            for (const auto& l : rt.model().tab().term->snapshot().lines)
                for (const auto& c : l.cells) t += c.text;
            return t;
        };
        const auto pump_until = [&](int ms, const std::function<bool()>& done) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            do {
                rt.settle([](const auto&) { return false; }, std::chrono::milliseconds(20));
                rt.tick();
                if (done()) return true;
            } while (std::chrono::steady_clock::now() < end);
            return false;
        };
        const hand::Config was = rt.model().cfg;
        rt.send(A::Msg{mayag::Edit<A::Model>{[addr4](A::Model& mm) {
            mm.env.keeper = true;
            mm.env.keep_address = addr4;
            mm.cfg.tabs_keep = true;
            mm.cfg.demo = false;   // real programs in new tabs
            mm.cfg.shell_cli = self_exe();   // hand --cat: the same echo on every OS
            mm.cfg.shell_args = {"--cat"};
        }}});
        rt.send(A::Msg{A::NewTab{}});
        const bool kept = pump_until(10000, [&] { return rt.model().tab().pty && rt.model().tab().kept; });
        ok(kept, "keep: tabs.keep -- a new tab's program runs in the keeper, its pty handed to the window");
        if (!kept)
            std::printf("    (pty %d kept %d starting %d launch %d tabs %zu, keeper lists %zu)\n", rt.model().tab().pty ? 1 : 0,
                        rt.model().tab().kept ? 1 : 0, rt.model().tab().starting ? 1 : 0, rt.model().tab().launch ? 1 : 0,
                        rt.model().tab_count(), kept::list(addr4).size());
        rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().input += "kept-in-app\r"; }}});
        ok(kept && pump_until(5000, [&] { return text().find("kept-in-app") != std::string::npos; }),
           "keep: ...typing reaches it and its echo the screen, straight through the window's own reader");
        const auto rows = kept::list(addr4);
        ok(rows.size() == 1 && rows.front().shown, "keep: ...the keeper lists it, shown by this window");
        // its title: only this window reads the tab's output, so it tells the keeper (ext named)
        rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().input += "\x1b]2;named-here\x07\r"; }}});
        ok(kept && pump_until(5000, [&] {
               const auto r = kept::list(addr4);
               return r.size() == 1 && r.front().title == "named-here";
           }),
           "keep: ...and by the title its program set: another window's tabs page names it");
        const std::size_t tabs_open = rt.model().tab_count();
        rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
        ok(rt.model().tab_count() == tabs_open - 1 && rt.model().closed.size() == 1 && rt.model().toast.card &&
               rt.model().toast.card->action == "undo" && kept::list(addr4).size() == 1,
           "keep: closing the tab takes it off the strip, but holds it a moment, still running, with an undo");
        rt.press_key(mayag::Key::r, mayag::Mods{.shift = true, .ctrl = true});
        ok(rt.model().tab_count() == tabs_open && rt.model().closed.empty() && rt.model().tab().kept && text().find("kept-in-app") != std::string::npos,
           "keep: ...ctrl+shift+r brings it back as it was, its screen and all");
        rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().input += "back-again\r"; }}});
        ok(pump_until(5000, [&] { return text().find("back-again") != std::string::npos; }), "keep: ...the same program: it still echoes");
        {   // put away: off the window, still running in the keeper; ctrl+shift+r has it back
            const std::size_t open_now = rt.model().tab_count();
            const std::uint64_t id = rt.model().tab().kept_tab;
            rt.press_key(mayag::Key::d, mayag::Mods{.shift = true, .ctrl = true});
            const bool off = id != 0 && rt.model().tab_count() == open_now - 1 && rt.model().away.size() == 1 && rt.model().away.back().id == id &&
                             rt.model().toast.card && rt.model().toast.card->action == "bring back";
            const bool free = pump_until(5000, [&] {
                const auto r = kept::list(addr4);
                return r.size() == 1 && r.front().id == id && !r.front().shown;
            });
            ok(off && free, "keep: ctrl+shift+d puts the tab away: off the strip, still running in the keeper, no window showing it");
            if (!(off && free))
                std::printf("    (id %llu tabs %zu->%zu away %zu rows %zu)\n", static_cast<unsigned long long>(id), open_now, rt.model().tab_count(),
                            rt.model().away.size(), kept::list(addr4).size());
            bool in_menu = false;   // the menu lists it, to be brought back
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.menu.open = true; mm.menu.kind = hand::MenuModel::Kind::pane; mm.menu.sid = mm.tab().sid; }}});
            for (const auto& act : hand::detail::menu_actions(rt.model()))
                in_menu = in_menu || (act.section.starts_with("PUT AWAY") && act.enabled);
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.menu.open = false; }}});
            ok(in_menu, "keep: ...the menu lists it under PUT AWAY");
            rt.press_key(mayag::Key::r, mayag::Mods{.shift = true, .ctrl = true});
            const bool back = pump_until(10000, [&] {
                const auto& m = rt.model();
                return m.tab_count() == open_now && m.away.empty() && m.tab().pty && m.tab().kept && m.tab().kept_tab == id &&
                       text().find("back-again") != std::string::npos;
            });
            ok(back, "keep: ...ctrl+shift+r brings it back: the same program, its screen from the keeper");
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().input += "after-away\r"; }}});
            ok(pump_until(5000, [&] { return text().find("after-away") != std::string::npos; }), "keep: ...and it answers as before");
            for (std::size_t i = 0; i < rt.model().tab_count(); ++i)   // a tab of the window's own: nothing to keep it running
                if (!rt.model().at(i).kept && !rt.model().at(i).page()) {
                    const std::size_t n = rt.model().tab_count();
                    rt.send(A::Msg{A::PutAway{rt.model().at(i).sid}});
                    ok(rt.model().tab_count() == n && rt.model().away.empty() && rt.model().toast.card &&
                           rt.model().toast.card->title == "this tab can't be put away",
                       "keep: ...a tab not kept is not put away (it would end): a toast says why");
                    break;
                }
        }
        {   // managed from the tabs page alone: to the background, back, and ended -- the keeper does each
            using W = hand::detail::TabRow::Where;
            const mayag::Mods cs{.shift = true, .ctrl = true};
            const std::uint64_t id = rt.model().tab().kept_tab;
            const std::size_t open_now = rt.model().tab_count();
            rt.send(A::Msg{A::NewTab{}});
            const bool second = pump_until(10000, [&] { return rt.model().tab().pty && rt.model().tab().kept && rt.model().tab().kept_tab != id && rt.model().tab().kept_tab != 0; });
            const std::uint64_t id2 = rt.model().tab().kept_tab;
            rt.press_key(mayag::Key::l, cs);
            const auto at = [&](std::uint64_t tab) {
                const auto rows = hand::detail::tab_rows(rt.model());
                for (std::size_t i = 0; i < rows.size(); ++i)
                    if (rows[i].tab == tab) return static_cast<int>(i);
                return -1;
            };
            const auto where = [&](std::uint64_t tab) -> std::optional<W> {
                const auto rows = hand::detail::tab_rows(rt.model());
                const int i = at(tab);
                return i < 0 ? std::nullopt : std::optional<W>{rows[static_cast<std::size_t>(i)].where};
            };
            const bool paged = second && rt.model().tab().tabs_page && where(id2) == W::here && where(id) == W::here;
            // ctrl+b on its row: off the window, running on; the page stays, and lists it in the background
            rt.send(A::Msg{A::TabsNav{.to = at(id2)}});
            rt.press_key(mayag::Key::b, mayag::Mods{.ctrl = true});
            const bool away = paged && pump_until(8000, [&] {
                const auto r = kept::list(addr4);
                return rt.model().tab().tabs_page && where(id2) == W::background &&
                       std::ranges::any_of(r, [&](const kept::Row& k) { return k.id == id2 && !k.shown; });
            });
            ok(away && rt.model().tab_count() == open_now + 1, "keep: from the tabs page, ctrl+b puts a tab in the background: it runs on, the page lists it there");
            if (!away) {
                const auto w2 = where(id2);
                const auto r = kept::list(addr4);
                const auto k2 = std::ranges::find_if(r, [&](const kept::Row& k) { return k.id == id2; });
                const auto l = rt.model().ssh.listed.find(addr4);
                std::printf("    (second %d, paged %d, tabs %zu, rows %zu; page in front %d, its row says %d, the keeper says shown %d, the page was told of %d tabs, away %zu)\n", second, paged,
                            rt.model().tab_count(), r.size(), rt.model().tab().tabs_page ? 1 : 0, w2 ? static_cast<int>(*w2) : -1, k2 == r.end() ? -1 : k2->shown ? 1 : 0,
                            l == rt.model().ssh.listed.end() ? -1 : static_cast<int>(l->second.size()), rt.model().away.size());
            }
            // del, del on its row: ended at its keeper, never opened
            rt.send(A::Msg{A::TabsNav{.to = at(id2)}});
            rt.press_key(mayag::Key::del);
            const bool asked = away && at(id2) >= 0 && hand::detail::tab_rows(rt.model())[static_cast<std::size_t>(at(id2))].armed &&
                               std::ranges::any_of(kept::list(addr4), [&](const kept::Row& k) { return k.id == id2; });
            rt.press_key(mayag::Key::del);
            const bool ended = asked && pump_until(10000, [&] {
                return std::ranges::none_of(kept::list(addr4), [&](const kept::Row& k) { return k.id == id2; }) && at(id2) < 0;
            });
            ok(ended && where(id) == W::here && std::ranges::any_of(kept::list(addr4), [&](const kept::Row& k) { return k.id == id; }),
               "keep: ...del asks, del again ends it: its program is gone from the keeper, its row from the page, the other tab untouched");
            if (!ended) std::printf("    (asked %d, rows %zu, listed %d)\n", asked, kept::list(addr4).size(), at(id2));
            rt.send(A::Msg{A::TabsNav{.to = at(id)}});
            rt.press_key(mayag::Key::enter);   // back to the tab the rest of this is about; the page goes
            ok(pump_until(5000, [&] { return !rt.model().tab().page() && rt.model().tab().kept_tab == id && rt.model().tab_count() == open_now; }),
               "keep: ...enter on a row goes to its tab, and the page is done");
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) {
                mm.toast.card.reset();
                mm.away.clear();
                mm.ssh.listed.clear();   // (this keeper's listing: the page is closed, and nothing follows it now)
                mm.ssh.tabs_page = {};
            }}});
        }
        {   // a window on another computer asks for a tab this one has (its keeper's relay: a take, then a streamed attach)
            namespace ext = keep::ext;
            const hand::SessionId home = rt.model().tab().sid;
            const std::uint64_t id = rt.model().tab().kept_tab;
            const auto far_text = [](const Window& w) { return w.snap.data.data + w.out; };
            // (a window that took the tab this instant may not be listening yet: asked again, as the card's enter would)
            const auto lend = [&](Window& w, std::uint64_t tab) {
                for (int go = 0; go < 5; ++go) {
                    w = Window{};
                    w.conn = ipc::Conn::connect(addr4);
                    w.send(thp::Hello{.who = "hand-test far", .place = "laptop", .caps = {"window=1048576"}});
                    w.send(ext::Take{.tab = tab});
                    w.send(thp::Attach{.tab = thp::TabId{tab}, .cols = 80, .rows = 24, .formats = {"vt"}});
                    (void)pump_until(6000, [&] {
                        w.take();
                        return rt.model().tab().lent || w.last<thp::Error>() != nullptr;
                    });
                    if (rt.model().tab().lent) return true;
                }
                return false;
            };
            Window far;
            const bool lent = id != 0 && lend(far, id);
            const bool there = lent && pump_until(5000, [&] {
                far.take();
                return far_text(far).find("after-away") != std::string::npos;
            });
            ok(lent && !rt.model().tab().pty && there,
               "keep: a window on another computer asks for a tab this one has: this one lets go, and the tab is there with its screen");
            if (!(lent && there)) {
                const auto* e = far.last<thp::Error>();
                std::printf("    (lent %d, there %d, said \"%s\", it has %zu bytes)\n", lent ? 1 : 0, there ? 1 : 0, e ? e->text.c_str() : "", far_text(far).size());
            }
            rt.tick();
            ok(lent && rt.node_rect(mayag::dsl::node_id("place.take")).has_value() &&
                   hand::view::tab_info(rt.model(), rt.model().active()).host == "open on laptop",
               "keep: ...here a card says which computer has it and offers it back, and its tab says so too");
            if (lent && hand::view::tab_info(rt.model(), rt.model().active()).host != "open on laptop")
                std::printf("    (its tab says \"%s\")\n", hand::view::tab_info(rt.model(), rt.model().active()).host.c_str());
            const std::string in0 = rt.model().tab().input;
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.cfg.tabs_type_takes = false; }}});
            rt.type("lost?");
            far.send(thp::In{.tab = thp::TabId{id}, .data = {"typed-there\r"}});
            const bool typed = lent && pump_until(5000, [&] {
                far.take();
                return far.out.find("typed-there") != std::string::npos;
            });
            ok(typed && rt.model().tab().input == in0, "keep: ...what is typed there reaches it; what is typed here goes nowhere (tabs.type_takes off)");
            rt.press_key(mayag::Key::enter);
            const bool back = lent && pump_until(10000, [&] {
                far.take();
                const auto& t = rt.model().tab();
                return t.pty && !t.lent && t.kept_tab == id && text().find("typed-there") != std::string::npos;
            });
            const auto* told = far.last<thp::Error>();
            ok(back && told != nullptr && told->code == 5 && !rt.node_rect(mayag::dsl::node_id("place.take")).has_value(),
               "keep: ...enter takes it back, what was typed there on its screen; the other computer is told it went");
            if (!back)
                std::printf("    (pty %d lent %d starting %d, toast \"%s\", screen \"%s\")\n", rt.model().tab().pty ? 1 : 0, rt.model().tab().lent ? 1 : 0,
                            rt.model().tab().starting ? 1 : 0, rt.model().toast.card ? rt.model().toast.card->body.c_str() : "", text().substr(0, 120).c_str());
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().input += "home-again\r"; }}});
            ok(back && pump_until(5000, [&] { return text().find("home-again") != std::string::npos; }) && text().find("lost?") == std::string::npos,
               "keep: ...and it answers here again");
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.cfg.tabs_type_takes = true; }}});
            {   // live at both places (tabs.mirror): what is typed there shows here as it is typed, the tab still there
                Window far2;
                const bool lent2 = back && lend(far2, id);
                const auto mirrored = [&] {
                    std::string s;
                    if (const auto& g = rt.model().tab().mirror)
                        for (const auto& l : g->lines)
                            for (const auto& c : l.cells) s += c.text;
                    return s;
                };
                // (typed once it shows the tab there: this window is `lent` the moment it is asked,
                // before it has let go, and what a link types into a tab it does not show yet is
                // dropped -- THP §5.1)
                const bool shown2 = lent2 && pump_until(5000, [&] {
                    far2.take();
                    return far2.snapshot;
                });
                if (shown2) far2.send(thp::In{.tab = thp::TabId{id}, .data = {"seen-live\r"}});
                const auto t_live = std::chrono::steady_clock::now();
                const bool live = shown2 && pump_until(8000, [&] {
                    far2.take();
                    return mirrored().find("seen-live") != std::string::npos;
                });
                const auto live_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t_live).count();
                rt.tick();
                ok(live && rt.model().tab().lent && !rt.model().tab().pty && rt.node_rect(mayag::dsl::node_id("place.take")).has_value(),
                   "keep: a tab another computer has is live here too (tabs.mirror): what is typed there shows here, and the tab stays there");
                if (live) std::printf("    (typed there, on the screen here %lld ms later)\n", static_cast<long long>(live_ms));
                else std::printf("    (lent %d, shown there %d, mirror %d: \"%s\")\n", lent2 ? 1 : 0, shown2 ? 1 : 0, rt.model().tab().mirror ? 1 : 0, mirrored().substr(0, 80).c_str());
                // the tab follows the keyboard (tabs.type_takes): typed in here, it is here, and what was typed is its program's
                rt.type("typed-here");
                rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().input += "\r"; }}});
                const bool mine = live && pump_until(10000, [&] {
                    far2.take();
                    const auto& t = rt.model().tab();
                    return t.pty && !t.lent && t.kept_tab == id && text().find("typed-here") != std::string::npos;
                });
                const auto* told2 = far2.last<thp::Error>();
                ok(mine && told2 != nullptr && told2->code == 5 && text().find("seen-live") != std::string::npos,
                   "keep: ...typing in it here takes it back, what was typed reaches its program, and the other computer is told it went (tabs.type_takes)");
                if (!mine)
                    std::printf("    (pty %d lent %d starting %d, screen \"%s\")\n", rt.model().tab().pty ? 1 : 0, rt.model().tab().lent ? 1 : 0, rt.model().tab().starting ? 1 : 0,
                                text().substr(0, 120).c_str());
            }
            {   // the other computer lets go without a word (it slept, its window closed): the tab carries on here, unasked
                Window far3;
                const bool lent3 = back && lend(far3, id);
                const bool named = lent3 && pump_until(5000, [&] {
                    far3.take();
                    return rt.model().tab().lent_seen;
                });
                far3 = Window{};   // its link is gone
                const bool free = named && pump_until(8000, [&] { return hand::detail::lent_free(rt.model(), rt.model().tab()); });
                rt.tick();
                const bool says = free && hand::view::tab_info(rt.model(), rt.model().active()).host == "the other computer let go";
                rt.type("x");   // any key: you are here
                const bool home3 = free && pump_until(10000, [&] {
                    const auto& t = rt.model().tab();
                    return t.pty && !t.lent && t.kept_tab == id;
                });
                ok(named && free && says && home3 && text().find("home-again") != std::string::npos,
                   "keep: the other computer lets go of a tab without a word: the card says so, and any key carries on here with its screen");
                if (!home3) std::printf("    (lent %d, named %d, free %d, says %d)\n", lent3 ? 1 : 0, named ? 1 : 0, free ? 1 : 0, says ? 1 : 0);
            }
            // one that ends over there closes here, as if it had ended here
            rt.send(A::Msg{A::NewTab{}});
            const bool second = pump_until(10000, [&] { return rt.model().tab().pty && rt.model().tab().kept && rt.model().tab().kept_tab != id; });
            const std::uint64_t id2 = rt.model().tab().kept_tab;
            const std::size_t n = rt.model().tab_count();
            Window far2;
            const bool lent2 = second && lend(far2, id2);
            far2.send(thp::End{.tab = thp::TabId{id2}});
            const bool closed = lent2 && pump_until(8000, [&] {
                far2.take();
                return rt.model().tab_count() == n - 1;
            });
            ok(closed, "keep: a tab that ends on the other computer closes here too");
            if (!closed && rt.model().tab().sid != home) {
                rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
                rt.send(A::Msg{A::ClosedDue{rt.model().closed_serial}});
            }
            if (const auto i = rt.model().tab_of(home)) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*i}}});
            (void)pump_until(5000, [&] { return kept::list(addr4).size() == 1; });
        }
        {   // a tab another computer took before this window opened: no pane here has it, so a word offers it back
            const hand::SessionId home = rt.model().tab().sid;
            std::uint64_t id = 0;
            if (auto t = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = addr4})) {
                id = t->tab;
                Pty gone{t->pty};
            }   // (the window that had it went: free)
            Window far;   // the other computer's keeper follows it
            far.conn = ipc::Conn::connect(addr4);
            far.send(thp::Hello{.who = "hand-test far", .caps = {"window=1048576"}});
            far.send(thp::Attach{.tab = thp::TabId{id}, .cols = 80, .rows = 24, .formats = {"vt"}});
            far.send(thp::In{.tab = thp::TabId{id}, .data = {"left-there\r"}});
            const bool offered = id != 0 && pump_until(5000, [&] {
                far.take();
                return rt.model().toast.card && rt.model().toast.card->action == "take them back";
            });
            bool in_menu = false;
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.menu.open = true; mm.menu.kind = hand::MenuModel::Kind::pane; mm.menu.sid = mm.tab().sid; }}});
            for (const auto& act : hand::detail::menu_actions(rt.model())) in_menu = in_menu || (act.section == "ON ANOTHER COMPUTER" && act.label.starts_with("Take back"));
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.menu.open = false; }}});
            ok(offered && rt.model().toast.card->title == "a tab of this computer is open on another one" && in_menu,
               "keep: a tab of this machine that only another computer shows, and no pane here: a word offers it back, and the menu lists it");
            const std::size_t n = rt.model().tab_count();
            rt.press_key(mayag::Key::r, mayag::Mods{.shift = true, .ctrl = true});
            const bool back = offered && pump_until(10000, [&] {
                far.take();
                const auto& t = rt.model().tab();
                return t.pty && t.kept && t.kept_tab == id && text().find("left-there") != std::string::npos;
            });
            const auto* told = far.last<thp::Error>();
            ok(back && rt.model().tab_count() == n + 1 && told != nullptr && told->code == 5,
               "keep: ...ctrl+shift+r takes it back: a tab here with its screen, and the other computer is told");
            if (!back) std::printf("    (offered %d, tabs %zu->%zu, lent %d, screen \"%s\")\n", offered ? 1 : 0, n, rt.model().tab_count(), rt.model().tab().lent ? 1 : 0,
                                   text().substr(0, 80).c_str());
            if (rt.model().tab().sid != home) {
                rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
                rt.send(A::Msg{A::ClosedDue{rt.model().closed_serial}});
            } else if (id != 0) {
                far.send(thp::End{.tab = thp::TabId{id}});
            }
            if (const auto i = rt.model().tab_of(home)) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*i}}});
            (void)pump_until(5000, [&] {
                far.take();
                return kept::list(addr4).size() == 1;
            });
        }
        if (const auto st = keep::status(addr4); st && st->does_places) {   // tabs open in a window on another machine: brought to this one, that window asked to let go
            namespace ext = keep::ext;
            using S = ext::PlaceInfo::State;
            const hand::SessionId home = rt.model().tab().sid;
            const std::string far_addr = address("far");
            const bool far_up = keep::ensure(far_addr);
            // that machine's window: a tab it shows (its pty handed over), and its ear for tabs wanted elsewhere
            auto ft = far_up ? kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = far_addr})
                             : std::nullopt;
            std::optional<Pty> fp;
            std::string seen;
            if (ft) {
                fp.emplace(ft->pty);
                fp->write("over-there\r");
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (seen.find("over-there") == std::string::npos && std::chrono::steady_clock::now() < end) {
                    std::string got;
                    (void)pty_read(fp->fd(), got, 20);
                    fp->tee(got);
                    seen += got;
                }
            }
            thpw::Win ear = thpw::hello(far_addr, {std::string{ext::kYieldCap}});
            // this machine's keeper reaches it, as ssh would
            thpw::Win link = thpw::hello(addr4);
            link.send(ext::Reach{.name = "farbox", .argv = {self_exe(), "keep", "--stdio", "--address", far_addr}});
            const auto place = [&] {
                link.take();
                return link.place("farbox");
            };
            const bool named = ft && pump_until(15000, [&] {
                const auto p = place();
                return p && p->state == S::up && p->open.size() == 1;
            });
            const std::size_t n = rt.model().tab_count();
            if (named) {   // as the places watch tells the window
                const ext::PlaceInfo p = *place();
                rt.send(A::Msg{A::PlaceNews{{kept::PlaceNow{.name = "farbox", .state = kept::PlaceNow::State::up, .tabs = p.tabs, .address = addr4,
                                                            .elsewhere = p.elsewhere,
                                                            .open = {{.tab = p.open.front().tab, .title = p.open.front().title, .cwd = p.open.front().cwd}}}}}});
                rt.send(A::Msg{A::BringOpen{"farbox"}});
            }
            const bool wanted = named && pump_until(8000, [&] {
                ear.take();
                return ear.last<ext::Yield>() != nullptr;
            });
            fp.reset();   // it lets go
            const bool here = wanted && pump_until(10000, [&] {
                const auto& t = rt.model().tab();
                return t.pty && t.kept && t.place == "farbox" && text().find("over-there") != std::string::npos;
            });
            ok(named && wanted && here && rt.model().tab_count() == n + 1,
               "keep: a tab open in a window on another machine, brought here: that window is asked and lets go, the tab comes with its screen");
            if (!here) std::printf("    (far keeper %d, listed %d, wanted %d, tabs %zu->%zu, screen \"%s\")\n", far_up ? 1 : 0, named ? 1 : 0, wanted ? 1 : 0, n,
                                   rt.model().tab_count(), text().substr(0, 80).c_str());
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().input += "typed-here\r"; }}});
            ok(here && pump_until(5000, [&] { return text().find("typed-here") != std::string::npos; }), "keep: ...and is typed into from here");
            if (rt.model().tab().sid != home) {   // closed: it ends there
                rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
                rt.send(A::Msg{A::ClosedDue{rt.model().closed_serial}});
            }
            (void)pump_until(5000, [&] { return kept::list(far_addr).empty(); });
            if (!kept::list(far_addr).empty()) {   // never brought: ended where it is
                ipc::Conn c = ipc::Conn::connect(far_addr);
                (void)c.send_all(thp::encode(thp::Hello{.who = "hand-test"}));
                for (const kept::Row& r : kept::list(far_addr)) (void)c.send_all(thp::encode(thp::End{.tab = thp::TabId{r.id}}));
            }
            link.send(ext::Leave{.name = "farbox"});
            (void)pump_until(3000, [&] { return !place().has_value(); });
            rt.send(A::Msg{A::PlaceNews{}});
            if (const auto i = rt.model().tab_of(home)) rt.send(A::Msg{A::SelectTab{hand::TabIndex{*i}}});
            (void)pump_until(5000, [&] { return kept::list(addr4).size() == 1; });
        }
        rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
        rt.send(A::Msg{A::ClosedDue{rt.model().closed_serial}});   // the moment passes
        ok(rt.model().closed.empty() && pump_until(5000, [&] { return kept::list(addr4).empty(); }),
           "keep: ...once its moment passes, its program ends (closing is not detaching)");
        {   // a split tab, closed and brought back: every pane counts, not only the focused one
            const auto split = [&] {
                rt.send(A::Msg{A::NewTab{}});
                (void)pump_until(10000, [&] { return static_cast<bool>(rt.model().tab().pty); });
                rt.send(A::Msg{A::SplitPane{}});
            };
            const auto close = [&] { rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}}); };
            const auto both = [&] { const auto& t = rt.model().tab(); return t.pty && t.panes.size() == 1 && t.panes.front().pty; };
            split();
            close();   // the new pane's shell may still be starting
            (void)pump_until(10000, [&] {
                const auto& c = rt.model().closed;
                return c.empty() || (c.back().tab.pty && c.back().tab.panes.front().pty);
            });
            rt.send(A::Msg{A::UndoClose{}});
            ok(pump_until(10000, both), "panes: a split tab closed while a pane was starting comes back with a shell in each");
            const hand::SessionId other = rt.model().tab().panes.empty() ? hand::kNoSession : rt.model().tab().panes.front().sid;
            close();
            rt.send(A::Msg{A::Exited{0, other}});
            const bool held = rt.model().closed.size() == 1;
            rt.send(A::Msg{A::UndoClose{}});
            ok(held && rt.model().closed.empty() && rt.model().tab().panes.empty() && rt.model().tab().pty,
               "panes: ...one whose program left meanwhile does not come back, the other does");
            rt.send(A::Msg{A::SplitPane{}});
            (void)pump_until(10000, both);
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().pty->end(); mm.tab().pty.reset(); }}});   // (a dropped ssh pane, in front)
            close();
            ok(rt.model().closed.size() == 1, "panes: ...a pane without a program in front does not end the others with no undo");
            rt.send(A::Msg{A::ClosedDue{0}});
            (void)pump_until(5000, [&] { return kept::list(addr4).empty(); });
        }
        if (std::filesystem::exists("/bin/sh")) {   // a big paste while the program is busy and silent (its reader asleep)
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) {
                mm.cfg.shell_cli = "/bin/sh";
                mm.cfg.shell_args = {"-c", "stty raw -echo; echo ready; sleep 1; head -c 300005 | tail -c 5; echo; echo over; sleep 600"};
            }}});
            rt.send(A::Msg{A::NewTab{}});
            (void)pump_until(10000, [&] { return text().find("ready") != std::string::npos; });
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.tab().input += std::string(300000, 'x') + "12345"; }}});
            ok(pump_until(10000, [&] { return text().find("over") != std::string::npos; }) && text().find("12345") != std::string::npos,
               "keep: a big paste into a busy, silent program reaches it whole once it reads");
            rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
            rt.send(A::Msg{A::ClosedDue{0}});
            (void)pump_until(5000, [&] { return kept::list(addr4).empty(); });
        }
        if (std::filesystem::exists("/bin/sh")) {   // what tmux drops on attach comes back here: marks, colours, keyboard mode, pictures
            const std::string script =
                "printf '\\033]133;A\\007$ \\033]133;B\\007make\\r\\n\\033]133;C\\007built\\r\\n\\033]133;D;2\\007"
                "\\033]133;A\\007$ \\033]133;B\\007\\033]11;rgb:01/02/03\\007\\033[>5u"
                "\\033_Ga=T,f=24,s=1,v=1,c=2,r=1,q=2;/wAA\\033\\\\MARK-READY'; sleep 600";
            rt.send(A::Msg{mayag::Edit<A::Model>{[script](A::Model& mm) { mm.cfg.shell_cli = "/bin/sh"; mm.cfg.shell_args = {"-c", script}; }}});
            rt.send(A::Msg{A::NewTab{}});
            const auto state = [&](const hand::Session& se) {
                const auto& t = *se.term;
                const auto& cs = t.commands();
                const bool marks = std::ranges::any_of(cs, [](const auto& c) { return c.finished && c.exit_code == 2; });
                const auto ov = t.overrides();
                return std::string{marks ? "marks " : "-marks "} + (ov.bg && *ov.bg == 0x010203u ? "bg " : "-bg ") +
                       (t.kitty_flags() == 5 ? "kitty " : "-kitty ") + (!t.pictures().empty() ? "picture" : "-picture");
            };
            const bool up = pump_until(10000, [&] { return rt.model().tab().kept && text().find("MARK-READY") != std::string::npos; });
            const std::string before = up ? state(rt.model().tab()) : std::string{"(never started)"};
            rt.press_key(mayag::Key::d, mayag::Mods{.shift = true, .ctrl = true});
            rt.press_key(mayag::Key::r, mayag::Mods{.shift = true, .ctrl = true});
            const bool back = up && pump_until(10000, [&] { return rt.model().away.empty() && rt.model().tab().pty && text().find("MARK-READY") != std::string::npos; });
            const std::string after = back ? state(rt.model().tab()) : "(not back: away " + std::to_string(rt.model().away.size()) + ", pty " +
                                                                       std::to_string(rt.model().tab().pty ? 1 : 0) + ", screen \"" + text().substr(0, 120) + "\")";
            ok(before == "marks bg kitty picture" && after == before,
               "keep: put away and back, a tab keeps what multiplexers drop: command marks, a program's colours, its keyboard mode, its picture");
            if (after != before || before != "marks bg kitty picture") std::printf("    (before: %s; after: %s)\n", before.c_str(), after.c_str());
            rt.send(A::Msg{A::CloseTab{hand::TabIndex{rt.model().active()}, hand::Confirm::given}});
            rt.send(A::Msg{A::ClosedDue{rt.model().closed_serial}});
            (void)pump_until(5000, [&] { return kept::list(addr4).empty(); });
            rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.cfg.shell_cli = self_exe(); mm.cfg.shell_args = {"--cat"}; }}});
        }
        {   // the last window's tabs come back as it had them: in order, split, named
            std::vector<std::uint64_t> ids;
            for (int n = 0; n < 3; ++n)
                if (auto t = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = addr4})) {
                    ids.push_back(t->tab);
                    Pty p{t->pty};
                }   // the window goes: they stay, free
            const auto leaf = [&](std::uint64_t id) {
                std::string a;
                for (const char c : addr4) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    a.push_back(kHex[static_cast<unsigned char>(c) >> 4]);
                    a.push_back(kHex[static_cast<unsigned char>(c) & 15]);
                }
                return "k:" + a + ":" + std::to_string(id);
            };
            if (ids.size() == 3) {
                // tab 1: "build", split side by side 30/70, its right pane focused; tab 2: one pane
                const std::string blob = "hand-layout 1\nactive 0\ntab 6275696c64 0 " + leaf(ids[1]) + " ( a 0.300 " + leaf(ids[0]) + " " + leaf(ids[1]) +
                                         " )\ntab - 0 " + leaf(ids[2]) + " " + leaf(ids[2]) + "\n";
                ok(kept::save_layout(addr4, "hand window", blob), "keep: a window's layout goes to the keeper");
                std::map<std::string, std::string> layouts;
                (void)pump_until(3000, [&] {   // (the keeper serves the two links in its own order)
                    layouts.clear();
                    (void)kept::list(addr4, &layouts);
                    return layouts["hand window"] == blob;
                });
                ok(layouts["hand window"] == blob, "keep: ...and the next window reads it back with the tabs");
                if (layouts["hand window"] != blob) {
                    std::printf("    (%zu layouts:", layouts.size());
                    for (const auto& [w, d] : layouts) std::printf(" [%s] %zu bytes", w.c_str(), d.size());
                    std::printf("; want %zu)\n", blob.size());
                }
                {   // a peer that says its piece and goes at once (no wait for an answer): it still counts
                    ipc::Conn c = ipc::Conn::connect(addr4);
                    (void)c.send_all(thp::encode(thp::Hello{.who = "hasty"}) + thp::encode(thp::Layout{.who = "hasty", .data = {"said"}}) +
                                     thp::encode(thp::Bye{}));
                }
                std::map<std::string, std::string> l2;
                ok(pump_until(3000, [&] {
                       l2.clear();
                       (void)kept::list(addr4, &l2);
                       return l2.contains("hasty") && l2["hasty"] == "said";
                   }),
                   "keep: what a window said before it went still counts (its socket broke under the keeper's answer)");
                const std::size_t before = rt.model().tab_count();
                std::vector<hand::msg::KeptTab> free;
                for (const std::uint64_t id : ids) free.push_back({.id = id, .title = "cat", .address = addr4});
                std::reverse(free.begin(), free.end());   // (in whatever order the keeper lists them)
                // as KeptTabs does at start (here beside the window's own tabs, not into its first)
                rt.send(A::Msg{mayag::Edit<A::Model>{[free, blob, addr4](A::Model& mm) {
                    Launch l;
                    l.keep = true;
                    l.keep_address = addr4;
                    std::vector<hand::msg::KeptTab> pool = free;
                    (void)hand::detail::restore_layout(mm, pool, blob, l, false);
                }}});
                const auto build = [&]() -> const hand::Session* {
                    for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                        if (rt.model().at(i).name == "build") return &rt.model().at(i);
                    return nullptr;
                };
                const hand::Session* bt = build();
                const bool split = bt != nullptr && bt->panes.size() == 1 && !bt->layout.empty() && bt->layout.across &&
                                   std::abs(bt->layout.ratio - 0.3f) < 0.01f;
                ok(split && rt.model().tab_count() == before + 2,
                   "keep: the last window's tabs come back as it had them -- the split at 30/70, its name, then the other tab");
                const bool up = pump_until(10000, [&] {
                    const hand::Session* s = build();
                    return s != nullptr && s->pty && s->panes.size() == 1 && s->panes[0].pty;
                });
                ok(up && build()->kept_tab == ids[1], "keep: ...both panes the programs that kept running, the one that had the focus has it");
                // what this window would give the next one: the same
                rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) {
                    for (std::size_t i = 0; i < mm.tab_count(); ++i)
                        if (mm.at(i).name == "build") mm.layout_saved = hand::detail::window_layout(mm);
                }}});
                const std::string again = rt.model().layout_saved;
                ok(again.find("tab 6275696c64 0 " + leaf(ids[1]) + " ( a 0.300 " + leaf(ids[0]) + " " + leaf(ids[1]) + " )") != std::string::npos,
                   "keep: ...and this window's layout says the same");
                if (!split) std::printf("    (tabs %zu -> %zu; build %d panes %zu)\n", before, rt.model().tab_count(), bt ? 1 : 0, bt ? bt->panes.size() : 0);
                for (int guard = 0; guard < 4; ++guard)   // end them
                    for (std::size_t i = 0; i < rt.model().tab_count(); ++i) {
                        const hand::Session& se = rt.model().at(i);
                        const bool ours = se.launch ? std::ranges::find(ids, se.launch->adopt) != ids.end()
                                                    : se.kept && std::ranges::find(ids, se.kept_tab) != ids.end();
                        if (ours) {
                            rt.send(A::Msg{A::CloseTab{hand::TabIndex{i}, hand::Confirm::given}});
                            break;
                        }
                    }
                rt.send(A::Msg{A::ClosedDue{0}});
                (void)pump_until(5000, [&] { return kept::list(addr4).empty(); });
                rt.send(A::Msg{mayag::Edit<A::Model>{[](A::Model& mm) { mm.layout_saved.clear(); }}});
            }
        }
        {   // a tab the last window left (it closed, crashed, updated): the next one opens it
            auto t = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--lines", "3"}}, kept::Want{.address = addr4});
            if (t) {
                Pty p{t->pty};
                std::string seen = p.prelude();
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (seen.find("line 3") == std::string::npos && std::chrono::steady_clock::now() < end) {
                    std::string got;
                    const bool alive = pty_read(p.fd(), got, 50);
                    p.tee(got);
                    seen += got;
                    if (!alive) break;
                }
            }   // ...and the window goes without a word
            const std::size_t before = rt.model().tab_count();
            const std::uint64_t id = t ? t->tab : 0;
            rt.send(A::Msg{mayag::Edit<A::Model>{[addr4](A::Model& mm) {
                Launch l;
                l.keep = true;
                l.keep_address = addr4;
                mm.first_launch = l;
            }}});
            rt.send(A::Msg{A::KeptTabs{.tabs = {{.id = id, .title = "lines", .address = addr4}, {.id = 777, .title = "theirs", .place = "dev", .address = addr4}}}});
            bool theirs = false;
            rt.model().each_session([&](const hand::Session& se) { theirs = theirs || (se.launch && se.launch->adopt == 777); });
            ok(rt.model().tab_count() == before && !theirs, "keep: ...and a tab in the background of another machine, which that window did not have, is left there");
            const auto adopted = [&]() -> const hand::Session* {
                const auto& m = rt.model();
                for (std::size_t i = 0; i < m.tab_count(); ++i)
                    if (m.at(i).pty && m.at(i).kept) return &m.at(i);
                return nullptr;
            };
            const auto screen = [](const hand::Session& se) {
                std::string s;
                for (const auto& l : se.term->snapshot().lines)
                    for (const auto& c : l.cells) s += c.text;
                return s;
            };
            const bool back = pump_until(10000, [&] {
                const hand::Session* se = adopted();
                return se != nullptr && screen(*se).find("line 3") != std::string::npos;
            });
            ok(t.has_value() && back, "keep: the last window's tab comes back in the next one, its screen as it was");
            if (!back) {
                const hand::Session* se = adopted();
                std::printf("    (tabs %zu->%zu adopted %d screen \"%s\")\n", before, rt.model().tab_count(), se ? 1 : 0,
                            se ? screen(*se).c_str() : "");
            }
            const auto now_rows = kept::list(addr4);
            ok(now_rows.size() == 1 && now_rows.front().shown, "keep: ...and is shown by it now");
            // its program never said where it is (no OSC 7): the OS does, where it
            // can say (not Windows), so a folder-titled tab says the folder, as
            // one of the window's own would
            if (!hand::proc_cwd(self_pid()).empty()) {
                rt.send(A::Msg{A::Probe{}});
                const bool where = pump_until(5000, [&] {
                    const hand::Session* se = adopted();
                    return se != nullptr && !se->proc_cwd.empty();
                });
                const hand::Session* se = adopted();
                std::error_code ec;
                ok(where && std::filesystem::is_directory(se->proc_cwd, ec),
                   "keep: ...its folder is known though the program never said it (tab titles, new tabs there)");
            }
            // the window keeps a tab of its own (closing its last one would
            // quit it, and every suite after this one with it)
            rt.send(A::Msg{mayag::Edit<A::Model>{[was](A::Model& mm) {
                mm.env.keeper = false;
                mm.env.keep_address.clear();
                mm.cfg = was;
            }}});
            if (rt.model().tab_count() == 1) rt.send(A::Msg{A::NewTab{}});
            for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                if (rt.model().at(i).kept) {
                    rt.send(A::Msg{A::CloseTab{hand::TabIndex{i}, hand::Confirm::given}});
                    rt.send(A::Msg{A::ClosedDue{rt.model().closed_serial}});   // held for an undo: its moment passes now
                    break;
                }
            (void)pump_until(5000, [&] { return kept::list(addr4).empty(); });
        }
        rt.send(A::Msg{mayag::Edit<A::Model>{[was](A::Model& mm) {
            mm.env.keeper = false;
            mm.env.keep_address.clear();
            mm.cfg = was;
        }}});
        for (int i = 0; i < 10; ++i) rt.tick();
        ok(rt.model().tab_count() >= 1 && !rt.model().tab().kept, "keep: the window lives on with a tab of its own");
    }

    // ── a tab that floods does not hold the keeper's other tabs up ───────────────
    // A link that reads its tabs through the keeper (another machine's keeper,
    // a terminal that takes no pty): one tab prints without end, a key goes to
    // another. The keeper serves both in turn -- no turn of its loop may be the
    // flood's alone.
    {
        using SClock = std::chrono::steady_clock;
        const std::string addr5 = address("fair");
        const std::filesystem::path fair_disk = std::filesystem::temp_directory_path() / ("hand-keep-fair-" + std::to_string(self_pid()));
        // (after the keeper, which writes there as it goes)
        const struct Gone { const std::filesystem::path& dir; ~Gone() { std::error_code ec; std::filesystem::remove_all(dir, ec); } } gone{fair_disk};
        keep::Keeper kk{keep::Options{.address = addr5, .linger_ms = -1, .disk = fair_disk.string()}};
        Window w = connect(kk, addr5);
        w.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = lines(40000000)});
        w.send(thp::Open{.req = 2, .cols = 80, .rows = 24, .argv = cat()});
        thp::TabId flood = thp::TabId::none, echo = thp::TabId::none;
        (void)until(kk, w, [&] {
            for (const auto& m : w.got)
                if (const auto* o = std::get_if<thp::Opened>(&m)) (o->req == 1 ? flood : echo) = o->tab;
            return flood != thp::TabId::none && echo != thp::TabId::none;
        }, 5000);
        w.send(thp::Attach{.tab = flood, .cols = 80, .rows = 24, .formats = {"vt"}});
        w.send(thp::Attach{.tab = echo, .cols = 80, .rows = 24, .formats = {"vt"}});
        std::size_t seen = w.got.size();
        std::uint64_t flood_at = 0, flood_acked = 0, flooded = 0, skipped = 0;
        int skips = 0;
        std::string echoed;
        double worst_step = 0.0, worst_work = 0.0;   // (a turn by the clock; and what of it this thread had a processor for)
        // (`rate`: the link takes this many bytes a second at most -- 0: all there is)
        double rate = 0.0, budget = 0.0;
        auto fed = SClock::now();
        const auto turn = [&] {
            const auto s0 = SClock::now();
            const std::uint64_t c0 = plat::thread_cpu_ns();
            (void)kk.step(0);
            worst_step = std::max(worst_step, std::chrono::duration<double, std::milli>(SClock::now() - s0).count());
            if (const std::uint64_t c1 = plat::thread_cpu_ns(); c0 != 0 && c1 >= c0) worst_work = std::max(worst_work, static_cast<double>(c1 - c0) / 1e6);
            if (rate <= 0.0) {
                w.take();
            } else {
                const auto now = SClock::now();
                budget = std::min(budget + std::chrono::duration<double>(now - fed).count() * rate, 65536.0);
                fed = now;
                (void)w.conn.flush();
                if (budget >= 4096.0) {
                    std::string bytes;
                    if (w.conn.read(bytes, static_cast<std::size_t>(budget)) > 0) w.in.feed(bytes);
                    budget -= static_cast<double>(bytes.size());
                    while (auto m = w.in.next()) w.got.push_back(std::move(*m));
                }
            }
            for (; seen < w.got.size(); ++seen) {
                if (const auto* s = std::get_if<thp::Snapshot>(&w.got[seen]); s && s->tab == flood) {
                    flood_at = flood_acked = s->at;
                    ++skips;
                    skipped += s->data.data.size();
                    w.send(thp::Ack{.tab = flood, .upto = flood_at});   // read: the next may follow
                }
                if (const auto* o = std::get_if<thp::Out>(&w.got[seen])) {
                    if (o->tab == flood) { flood_at += o->data.data.size(); flooded += o->data.data.size(); }
                    else echoed += o->data.data;
                }
            }
            if (flood_at - flood_acked >= (256u << 10)) {   // it reads as fast as it is sent to
                flood_acked = flood_at;
                w.send(thp::Ack{.tab = flood, .upto = flood_at});
            }
            w.got.clear();
            seen = 0;
            w.out.clear();
        };
        const auto spin = [&](int ms) { for (const auto end = SClock::now() + std::chrono::milliseconds(ms); SClock::now() < end;) turn(); };
        spin(300);   // the flood under way
        // What a turn may take is what it takes this build to read what one turn
        // covers of a flood (a 32nd of the ring, 256 KB), several times over: 2 ms
        // as shipped, twenty under a thread sanitizer -- where 40 ms was a limit
        // on the sanitizer (41.5 on CI), not on the keeper.
        double step_limit = 40.0, quarter_ms = 0.0;
        {
            std::string text;
            for (int i = 0; text.size() < (256u << 10); ++i) text += "line " + std::to_string(i) + "\r\n";
            toe::term::Model m{toe::term::Config{}, toe::Extent{80, 24}};
            const auto c0 = SClock::now();
            (void)toe::term::feed_output(m, text);
            const double ms = std::chrono::duration<double, std::milli>(SClock::now() - c0).count();
            step_limit = std::max(step_limit, ms * 6.0);
            quarter_ms = ms;
            if (step_limit > 40.0) std::printf("    (this build reads 256 KB in %.1f ms: a turn may take %.0f)\n", ms, step_limit);
        }
        const auto keys = [&](const char* what, double limit_ms) {
            worst_step = worst_work = 0.0;
            flooded = skipped = 0;
            skips = 0;
            std::vector<double> lat;
            const auto t0 = SClock::now();
            for (int i = 0; i < 40; ++i) {
                const std::string mark = "k" + std::to_string(1000 + i) + "!";
                const auto kt = SClock::now();
                w.send(thp::In{.tab = echo, .data = {mark}});
                while (echoed.find(mark) == std::string::npos && SClock::now() - kt < std::chrono::seconds(3)) turn();
                if (echoed.find(mark) != std::string::npos) lat.push_back(std::chrono::duration<double, std::milli>(SClock::now() - kt).count());
                echoed.clear();
                spin(15);
            }
            const double secs = std::chrono::duration<double>(SClock::now() - t0).count();
            std::ranges::sort(lat);
            const double med = lat.empty() ? 1e9 : lat[lat.size() / 2], worst = lat.empty() ? 1e9 : lat.back();
            // The keeper's own work, where the OS says it; and nine echoes in ten by
            // the clock: the thread and `cat` wait for a processor on a busy machine
            // (one of forty once, at a load of 32), and a keeper that holds keys up
            // behind a flood holds up every one of them.
            const double turn_ms = plat::thread_cpu_ns() != 0 ? worst_work : worst_step;
            const double most = lat.empty() ? 1e9 : lat[lat.size() * 9 / 10];
            std::printf("    (%s, the flood at %.1f MB/s and %d skips ahead of %.0f KB each: a key's echo median %.2f ms, nine in ten %.1f, worst %.1f ms, %zu of 40; the keeper's longest turn %.1f ms, %.1f of work)\n", what,
                        static_cast<double>(flooded) / 1e6 / std::max(secs, 1e-3), skips, skips != 0 ? static_cast<double>(skipped) / 1e3 / skips : 0.0, med, most, worst, lat.size(), worst_step, turn_ms);
            return lat.size() == 40 && most < limit_ms && turn_ms < step_limit;
        };
        ok(keys("a link that takes all it is sent", 60.0), "keep: a tab that floods does not hold another tab's keys up, nor the keeper's loop");
        // the flood faster than the link: what waits in front of the echo is what the socket holds, not the flood
        rate = 4e6;
        fed = SClock::now();
        spin(300);
        ok(keys("a link of 4 MB/s", 400.0), "keep: ...nor on a link slower than the flood: the echo goes in ahead of it");
        rate = 0.0;
        // ...nor does keeping it on disk. The flooding tab changes size, so it is
        // written again two seconds on, megabytes of what it printed since not in
        // the keeper's screen yet -- which the write folded in first, all at once
        // (a ring's worth through the emulator: nothing went to any link meanwhile).
        // What is asked is the keeper's own work in a turn, where the OS says it: this
        // keeper is in the check's process and has no child for its disk, so the fsync
        // is in its turn too, and that is the disk's time -- 71.5 ms once on a Mac in
        // CI, where the same check passed in the run beside it.
        w.send(thp::Size{.tab = flood, .cols = 100, .rows = 30});
        spin(300);   // (the resize itself folds the tail in: not what is asked here)
        worst_step = worst_work = 0.0;
        flooded = 0;
        spin(2600);
        {
            const auto on_disk = keep::disk::read_tab(fair_disk.string(), static_cast<std::uint64_t>(flood));
            const bool written = on_disk && on_disk->cols == 100;
            const bool measured = plat::thread_cpu_ns() != 0;
            std::printf("    (the flooding tab on disk at its new size: %s; %.1f MB of it came meanwhile; the keeper's longest turn %.1f ms, %.1f of work)\n", written ? "yes" : "no",
                        static_cast<double>(flooded) / 1e6, worst_step, measured ? worst_work : worst_step);
            ok(written && flooded != 0 && (measured ? worst_work : worst_step) < step_limit, "keep/disk: a tab in full flood is kept on disk without the keeper's loop standing still for it");
        }
        // ...nor does a new size, which every byte printed for the old one is read
        // before: a ring's worth of them (8 MB: 32 of those quarters), when the
        // keeper's screen was let fall that far behind. The least of four, in the
        // keeper's own work: what a turn has to take, not what else took the machine.
        {
            double least = 1e9;
            for (const int cols : {90, 110, 95, 105}) {
                spin(300);
                worst_step = worst_work = 0.0;
                w.send(thp::Size{.tab = flood, .cols = static_cast<std::uint16_t>(cols), .rows = 30});
                spin(60);
                least = std::min(least, plat::thread_cpu_ns() != 0 ? worst_work : worst_step);
            }
            const double limit = 5.0 + quarter_ms * 10.0;
            std::printf("    (a new size in the flood: a turn of %.1f ms at least; %.1f allowed)\n", least, limit);
            ok(least < limit, "keep: a tab in full flood takes a new size without the keeper's loop standing still for it");
        }
        w.send(thp::End{.tab = flood});
        w.send(thp::End{.tab = echo});
        for (int i = 0; i < 40; ++i) (void)kk.step(5);
    }
}

}  // namespace hand::cli::checks

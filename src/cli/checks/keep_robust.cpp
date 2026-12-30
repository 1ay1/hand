// hand::cli::checks — the keeper under fire, and becoming a new binary in
// place (core/keep.hpp's robustness contract, docs/design/persistent-tabs.md §10).
//
// The keeper holds every tab, so these check what a user would lose
// everything to if it went wrong:
//
//   * any terminal can show a kept tab: a `vt` snapshot (no toe pack) gives
//     the screen and history back exactly
//   * a peer that sends junk, speaks out of turn, or asks for a 65535x65535
//     grid costs only its own link; the other links never notice
//   * a program that ignores SIGHUP is killed after the grace, and every
//     ended program is reaped: no zombies, ever
//   * input to a program that is not reading never stalls the keeper
//   * a terminal that stops acknowledging skips ahead with a fresh snapshot;
//     the program is never throttled by it
//   * the keeper upgrades in place -- same pid, every tab, every link, every
//     handed-off pty carried through exec -- on request, and by itself when
//     its binary is replaced on disk; and a binary that cannot take over is
//     refused by a dry run, leaving the running keeper untouched

#include "suites.hpp"

#include "../../core/keep_disk.hpp"

#include <hand/core/ipc.hpp>
#include <hand/core/keep.hpp>
#include <hand/core/kept.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>
#include <hand/core/pty.hpp>

#include <toe/term/pack.hpp>
#include <toe/term/update.hpp>
#include <toe/thp/thp.hpp>

#include <mayag/core/target.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <variant>
#include <vector>

#if !MAYAG_OS_WINDOWS
#include <cerrno>
#include <csignal>
#include <sys/ioctl.h>
#include <sys/types.h>
#endif

namespace hand::cli::checks {

namespace {

namespace thp = toe::thp;
using Clock = std::chrono::steady_clock;

/// One terminal's end of a link.
struct Win {
    ipc::Conn conn;
    thp::Decoder<thp::Down> in;
    std::vector<thp::Down> got;
    std::string out;     ///< every `out` byte, in order
    std::string after;   ///< ...since the last snapshot (what a terminal feeds on top of it)
    bool snapshot = false;
    int snapshots = 0;
    thp::Snapshot snap;
    std::map<std::uint64_t, std::int32_t> ended;   ///< tab -> code

    /// Queued, never a blocking send: an in-process keeper runs on THIS
    /// thread, and only reads what we send while until() steps it.
    template <class M>
    void send(const M& m) { (void)conn.send(thp::encode(m)); }
    void take() {
        (void)conn.flush();
        std::string bytes;
        if (conn.read(bytes) > 0) in.feed(bytes);
        while (auto m = in.next()) {
            if (const auto* o = std::get_if<thp::Out>(&*m)) {
                out += o->data.data;
                after += o->data.data;
            }
            if (const auto* s = std::get_if<thp::Snapshot>(&*m)) {
                snapshot = true;
                ++snapshots;
                snap = *s;
                after.clear();
            }
            if (const auto* e = std::get_if<thp::Ended>(&*m)) ended[static_cast<std::uint64_t>(e->tab)] = e->code;
            if (const auto* p = std::get_if<thp::Ping>(&*m)) send(thp::Pong{.id = p->id});   // (§7.1: at once)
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

/// In-process keeper: step it and read `w` until `done` or `ms`.
bool until(keep::Keeper& k, Win& w, const std::function<bool()>& done, int ms) {
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < end) {
        (void)k.step(5);
        w.take();
        if (done()) return true;
    }
    return false;
}
/// A keeper in another process: just read.
bool until(Win& w, const std::function<bool()>& done, int ms) {
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < end) {
        std::string bytes;
        if (w.conn.read_wait(bytes, 20) > 0) w.in.feed(bytes);
        w.take();
        if (done()) return true;
    }
    return false;
}

Win hello(const std::string& addr, const std::vector<std::string>& caps = {}) {
    Win w;
    w.conn = ipc::Conn::connect(addr);
    w.send(thp::Hello{.who = "hand-test", .caps = caps});
    return w;
}
Win connect(keep::Keeper& k, const std::string& addr, const std::vector<std::string>& caps = {}) {
    Win w = hello(addr, caps);
    (void)until(k, w, [&] { return w.last<thp::Tabs>() != nullptr; }, 2000);
    return w;
}
Win connect(const std::string& addr) {
    Win w = hello(addr);
    (void)until(w, [&] { return w.last<thp::Tabs>() != nullptr; }, 3000);
    return w;
}

thp::TabId open(keep::Keeper* k, Win& w, std::vector<std::string> argv, std::uint32_t req) {
    w.send(thp::Open{.req = req, .cols = 80, .rows = 24, .argv = std::move(argv)});
    const auto got = [&] {
        for (const auto& m : w.got)
            if (const auto* o = std::get_if<thp::Opened>(&m); o && o->req == req) return true;
        return false;
    };
    if (k != nullptr) (void)until(*k, w, got, 5000);
    else (void)until(w, got, 5000);
    for (const auto& m : w.got)
        if (const auto* o = std::get_if<thp::Opened>(&m); o && o->req == req) return o->tab;
    return thp::TabId::none;
}

std::string address(const char* name) {
    return ipc::keep_address(std::string{"keep-test-"} + name + "-" + std::to_string(self_pid()));
}
std::vector<std::string> cat() { return {self_exe(), "--cat"}; }
std::vector<std::string> lines(int n) { return {self_exe(), "--lines", std::to_string(n)}; }

/// Everything a model holds, history and screen, as text (one line per row).
std::string text(const toe::term::Model& m) {
    const auto& s = m.screen;
    std::string t;
    const std::int64_t rows = s.viewport_to_abs(0) + s.scroll_offset() + s.size().rows;
    for (std::int64_t r = 0; r < rows; ++r) {
        std::string line;
        for (const auto& c : s.abs_row_cells(r)) line.push_back(c.cp > 0 && c.cp < 0x80 ? static_cast<char>(c.cp) : ' ');
        while (!line.empty() && line.back() == ' ') line.pop_back();
        t += line;
        t += '\n';
    }
    return t;
}
/// The screen a terminal shows after `bytes` -- what `--lines n` leaves.
toe::term::Model shown(std::string_view bytes, int cols, int rows) {
    toe::term::Model m{toe::term::Config{}, toe::Extent{cols, rows}};
    (void)toe::term::feed_output(m, bytes);
    return m;
}
std::string printed(int n) {
    std::string s;
    for (int i = 1; i <= n; ++i) s += "line " + std::to_string(i) + "\r\n";
    return s;
}

#if !MAYAG_OS_WINDOWS
/// The pid behind a tab: a window that asks for the handoff is told it.
std::int32_t pid_of(keep::Keeper& k, const std::string& addr, thp::TabId tab) {
    Win h = connect(k, addr);
    h.send(thp::Attach{.tab = tab, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}, .flags = thp::Attach::kHandoff});
    (void)until(k, h, [&] { return h.last<thp::Handoff>() != nullptr; }, 3000);
    const auto* ho = h.last<thp::Handoff>();
    const std::int32_t pid = ho != nullptr ? static_cast<std::int32_t>(ho->pid) : -1;
    h.send(thp::Detach{.tab = tab});
    h.send(thp::Bye{});
    (void)until(k, h, [] { return false; }, 60);   // (steps the keeper and flushes what we queued)
    return pid;
}
/// Gone and reaped: not even a zombie answers kill(pid, 0).
bool reaped(std::int32_t pid) { return pid > 0 && ::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH; }
#endif

/// Read the window's own pty (as fx/reader.cpp does) until `what` shows.
bool read_until(const Pty& p, std::string& seen, std::string_view what) {
    const auto end = Clock::now() + std::chrono::seconds(10);
    while (seen.find(what) == std::string::npos && Clock::now() < end) {
        std::string got;
        const bool alive = pty_read(p.fd(), got, 50);
        p.tee(got);
        seen += got;
        if (!alive) break;
    }
    return seen.find(what) != std::string::npos;
}

bool keeper_up(const std::string& addr) {
    for (int i = 0; i < 150; ++i) {
        if (ipc::Conn::connect(addr).ok()) return true;
        mayag::pause_for(std::chrono::milliseconds(20));
    }
    return false;
}

}  // namespace

void keep_robust(Runtime& /*rt*/, mayag::Vec2 /*size*/, Check& ok) {
    // ── any terminal: the `vt` snapshot (THP §6, REQUIRED) ────────────────
    {
        const std::string addr = address("vt");
        keep::Keeper k{keep::Options{.address = addr, .ring = 16u << 10, .linger_ms = -1}};
        Win w = connect(k, addr);
        const auto* hi = w.last<thp::Hello>();
        ok(hi != nullptr && hi->cap("snap").has_value() && hi->cap("snap")->find("vt") != std::string_view::npos,
           "keep/vt: the keeper offers `vt` snapshots");
        const thp::TabId t = open(&k, w, lines(3000), 1);
        for (int i = 0; i < 300; ++i) (void)k.step(5);   // 3000 lines to nobody, through a 16 KiB ring
        Win v = connect(k, addr);
        v.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"vt"}});
        const bool got = until(k, v, [&] { return v.snapshot && (v.snap.data.data + v.after).find("line 3000") != std::string::npos; }, 15000);
        ok(got && v.snap.format == "vt", "keep/vt: a terminal that reads only VT is given a `vt` snapshot");
        const toe::term::Model there = shown(v.snap.data.data + v.after, v.snap.cols, v.snap.rows);
        const toe::term::Model truth = shown(printed(3000), 80, 24);
        ok(got && text(there) == text(truth), "keep/vt: ...and it rebuilds all 3000 lines, history and screen, exactly");
        if (got && text(there) != text(truth)) {
            const std::string a = text(there), b = text(truth);
            std::printf("    (%zu vs %zu bytes of text; snapshot %zu bytes)\n", a.size(), b.size(), v.snap.data.data.size());
            // where they part: the first row that differs, and how each ends
            const auto part = static_cast<std::size_t>(std::ranges::mismatch(a, b).in1 - a.begin());
            const std::size_t bol = part == 0 ? 0 : a.rfind('\n', part - 1) + 1;   // (npos + 1 is 0)
            const auto row = [](const std::string& s, std::size_t at) {
                return s.substr(std::min(at, s.size()), 48);
            };
            const auto end = [](const std::string& s) { return s.substr(s.size() > 48 ? s.size() - 48 : 0); };
            const auto shown_as = [](std::string s) {
                std::ranges::replace(s, '\n', '|');
                return s;
            };
            std::printf("    (row %lld: \"%s\" vs \"%s\"; ends \"%s\" vs \"%s\")\n",
                        static_cast<long long>(std::count(a.begin(), a.begin() + static_cast<std::ptrdiff_t>(bol), '\n')),
                        shown_as(row(a, bol)).c_str(), shown_as(row(b, bol)).c_str(), shown_as(end(a)).c_str(), shown_as(end(b)).c_str());
        }
        Win n = connect(k, addr);
        n.send(thp::Attach{.tab = t, .cols = 80, .rows = 24});   // lists no format at all
        ok(until(k, n, [&] { return n.snapshot; }, 5000) && n.snap.format == "vt", "keep/vt: ...and so is one that lists no formats");
        n.send(thp::End{.tab = t});
        (void)until(k, n, [&] { return n.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
    }

    // ── a screen kept in the middle of a sequence ─────────────────────────────────
    // The ring moves on by bytes, not by sequences: the screen a window is given
    // stood wherever that was, with what followed it. Inside a colour or a
    // character, the rest of it was printed as text.
    if (std::filesystem::exists("/bin/sh")) {
        const std::string addr = address("cut");
        keep::Keeper k{keep::Options{.address = addr, .ring = 16u << 10, .linger_ms = -1}};
        Win w = connect(k, addr);
        // (each a byte longer than the one before: they are cut in as many places)
        const std::string script = "i=0; while [ $i -lt 1500 ]; do printf '\\033[38;5;196;48;5;17mred\\033[0m \\342\\224\\200\\342\\224\\200 \\033]0;title\\033\\\\%s\\n' \"$1\"; i=$((i+1)); done; printf done; exec sleep 60";
        constexpr int kTabs = 8;
        std::vector<thp::TabId> all;
        for (int i = 0; i < kTabs; ++i) all.push_back(open(&k, w, {"/bin/sh", "-c", script, "sh", std::string(static_cast<std::size_t>(i + 1), 'x')}, static_cast<std::uint32_t>(i + 1)));
        for (int i = 0; i < 400; ++i) (void)k.step(5);   // all of it to nobody, through a 16 KiB ring
        int whole = 0;
        std::string first;
        for (int i = 0; i < kTabs; ++i) {
            Win v = connect(k, addr);
            v.send(thp::Attach{.tab = all[static_cast<std::size_t>(i)], .cols = 80, .rows = 24, .formats = {"vt"}});
            (void)until(k, v, [&] { return v.snapshot && (v.snap.data.data + v.after).find("done") != std::string::npos; }, 15000);
            const std::string got = v.snapshot ? text(shown(v.snap.data.data + v.after, 80, 24)) : std::string{};
            std::string want;
            for (int n = 0; n < 1500; ++n) want += "red    " + std::string(static_cast<std::size_t>(i + 1), 'x') + "\n";
            if (got == want + "done\n") ++whole;
            else if (first.empty()) {
                const auto at = static_cast<std::size_t>(std::ranges::mismatch(got, want).in1 - got.begin());
                first = got.substr(at > 40 ? at - 40 : 0, 90);
                std::ranges::replace(first, '\n', '|');
            }
            v.send(thp::End{.tab = all[static_cast<std::size_t>(i)]});
            (void)until(k, v, [&] { return v.ended.contains(static_cast<std::uint64_t>(all[static_cast<std::size_t>(i)])); }, 5000);
        }
        ok(whole == kTabs, "keep: a screen kept in the middle of a colour, a title or a character goes on with the whole of it");
        if (whole != kTabs) std::printf("    (%d of %d; \"%s\")\n", whole, kTabs, first.c_str());
    }

    // ── what a tab printed is read at the size it was printed for ─────────────
    if (std::filesystem::exists("/bin/sh")) {
        const std::string addr = address("sz");
        keep::Keeper k{keep::Options{.address = addr, .linger_ms = -1}};
        Win a = connect(k, addr), b = connect(k, addr);
        // a program that draws by its screen's size: each word it reads goes on its tty's last row
        const std::string script = "stty -echo; echo ready; while read -r w; do printf '\\033[%s;1H%s\\033[K' \"$(stty size | cut -d' ' -f1)\" \"$w\"; done";
        const thp::TabId t = open(&k, a, {"/bin/sh", "-c", script}, 1);
        a.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"vt"}});
        (void)until(k, a, [&] { return a.out.find("ready") != std::string::npos; }, 5000);
        a.send(thp::In{.tab = t, .data = {"one\r"}});
        const bool one = until(k, a, [&] { return a.out.find("\x1b[24;1Hone") != std::string::npos; }, 5000) && a.snapshots == 0;
        const std::uint64_t have = a.out.size();   // (all of it came as `out`, from the tab's start)
        // a window of another size takes it, and the program draws for that one
        b.send(thp::Attach{.tab = t, .cols = 100, .rows = 40, .formats = {"vt"}});
        b.send(thp::In{.tab = t, .data = {"two\r"}});
        const bool two = until(k, b, [&] { return b.out.find("\x1b[40;1Htwo") != std::string::npos; }, 5000);
        (void)until(k, a, [] { return false; }, 30);
        // the first window again, from where it was: the bytes since were drawn for 100x40 -- on its 80x24
        // they put "two" over "one". It gets the screen instead, as its own size makes it.
        const int before = a.snapshots;
        a.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .have = have, .formats = {"vt"}});
        const bool whole = until(k, a, [&] { return a.snapshots > before; }, 3000);
        const std::string txt = whole ? text(shown(a.snap.data.data + a.after, a.snap.cols, a.snap.rows)) : std::string{};
        ok(one && two && whole && a.snap.cols == 80 && a.snap.rows == 24 && txt.find("one") != std::string::npos && txt.find("two") != std::string::npos,
           "keep: a window back for a tab another showed at another size gets its screen, not the bytes since (drawn for that size)");
        if (!(one && two && whole)) std::printf("    (one %d two %d whole %d, %zu bytes since)\n", one ? 1 : 0, two ? 1 : 0, whole ? 1 : 0, a.out.size() - static_cast<std::size_t>(have));
        // ...and one that comes back at the size everything since was drawn for goes on at the byte
        a.send(thp::In{.tab = t, .data = {"three\r"}});
        (void)until(k, a, [&] { return a.after.find("three") != std::string::npos; }, 5000);
        const std::uint64_t at = a.snap.at + a.after.size();
        a.send(thp::Detach{.tab = t});
        const int before2 = a.snapshots;
        a.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .have = at, .formats = {"vt"}});
        a.send(thp::In{.tab = t, .data = {"four\r"}});
        ok(whole && until(k, a, [&] { return a.after.find("four") != std::string::npos; }, 5000) && a.snapshots == before2,
           "keep: ...back at the same size, it resumes at the byte: no snapshot, no redraw");
        a.send(thp::End{.tab = t});
        (void)until(k, a, [&] { return k.tabs() == 0; }, 5000);
    }

    // ── hostile and broken peers cost only themselves ─────────────────────
    {
        const std::string addr = address("rb");
        keep::Keeper k{keep::Options{.address = addr, .linger_ms = -1}};
        Win c = connect(k, addr);
        const thp::TabId t = open(&k, c, cat(), 1);
        c.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}});
        c.send(thp::In{.tab = t, .data = {"one\r"}});
        (void)until(k, c, [&] { return c.out.find("one") != std::string::npos; }, 5000);
        const std::size_t links = k.links();

        ipc::Conn junk = ipc::Conn::connect(addr);   // not THP at all
        (void)junk.send_all(std::string("\xff\xff\xff\x7fjunk that is not a frame", 28));
        ipc::Conn rude = ipc::Conn::connect(addr);   // THP, but no hello first
        (void)rude.send_all(thp::encode(thp::End{.tab = t}));
        for (int i = 0; i < 40 && k.links() != links; ++i) (void)k.step(5);
        const bool dropped = until(k, c, [&] { return k.links() == links; }, 3000);
        c.send(thp::In{.tab = t, .data = {"still-here\r"}});
        ok(dropped && until(k, c, [&] { return c.out.find("still-here") != std::string::npos; }, 5000) && k.tabs() == 1,
           "keep/robust: junk, and a frame before hello, drop those links; the tab and the other link never notice");

        c.send(thp::Size{.tab = t, .cols = 65535, .rows = 65535});
        for (int i = 0; i < 10; ++i) (void)k.step(5);
        Win look = connect(k, addr);
        const auto* tabs = look.last<thp::Tabs>();
        const bool clamped = tabs != nullptr && !tabs->list.empty() && tabs->list[0].cols <= 2000 && tabs->list[0].rows <= 1000;
        c.send(thp::In{.tab = t, .data = {"after-the-size\r"}});
        ok(clamped && until(k, c, [&] { return c.out.find("after-the-size") != std::string::npos; }, 5000),
           "keep/robust: a 65535x65535 grid is clamped to what a screen can be, not allocated");

#if !MAYAG_OS_WINDOWS
        // a program that ignores SIGHUP and never reads its input
        const thp::TabId s = open(&k, c, {self_exe(), "--stubborn"}, 2);
        const std::int32_t spid = pid_of(k, addr, s), cpid = pid_of(k, addr, t);
        Win d = connect(k, addr);
        d.send(thp::Attach{.tab = s, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}});
        d.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .have = 0, .formats = {"x-toe-pack-1"}});
        (void)until(k, d, [&] { return d.out.find("stubborn") != std::string::npos; }, 5000);
        const auto t0 = Clock::now();
        d.send(thp::In{.tab = s, .data = {std::string(1u << 20, 'x')}});   // a megabyte it will never read
        d.send(thp::In{.tab = t, .data = {"ping\r"}});
        const bool answered = until(k, d, [&] { return d.out.find("ping") != std::string::npos; }, 5000);
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        ok(answered && took < 1000, "keep/robust: a megabyte typed into a program that is not reading stalls nothing (the other tab answers at once)");
        if (!answered || took >= 1000) std::printf("    (the other tab answered after %lld ms)\n", static_cast<long long>(took));

        const auto e0 = Clock::now();
        d.send(thp::End{.tab = s});
        const bool gone = until(k, d, [&] { return d.ended.contains(static_cast<std::uint64_t>(s)); }, 8000);
        const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - e0).count();
        ok(gone && waited >= 2500 && reaped(spid), "keep/robust: a program that ignores the hangup is killed after the grace, and reaped");
        if (!gone || !reaped(spid)) std::printf("    (ended %d after %lld ms, pid %d reaped %d)\n", gone ? 1 : 0, static_cast<long long>(waited), spid, reaped(spid) ? 1 : 0);
        d.send(thp::End{.tab = t});
        const bool cat_gone = until(k, d, [&] { return d.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
        for (int i = 0; i < 10; ++i) (void)k.step(5);
        ok(cat_gone && reaped(cpid) && k.tabs() == 0, "keep/robust: an ended tab's program leaves no zombie behind");

        // the window that holds a tab goes (updated, crashed) in the very turn the next one asks for it
        const thp::TabId n = open(&k, c, cat(), 3);
        const thp::Attach take{.tab = n, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}, .flags = thp::Attach::kHandoff};
        Win was = connect(k, addr), next = connect(k, addr);
        was.send(take);
        const bool held = until(k, was, [&] { return was.last<thp::Handoff>() != nullptr; }, 3000);
        was.conn = {};
        next.send(take);
        ok(held && until(k, next, [&] { return next.last<thp::Handoff>() != nullptr || next.last<thp::Error>() != nullptr; }, 3000) && next.last<thp::Error>() == nullptr,
           "keep/robust: a tab asked for as the window that had it goes is given, not refused for a window that is no more");
        if (const auto* e = next.last<thp::Error>()) std::printf("    (refused: %s)\n", e->text.c_str());
        c.send(thp::End{.tab = n});
        (void)until(k, c, [&] { return k.tabs() == 0; }, 5000);
#else
        c.send(thp::End{.tab = t});
        (void)until(k, c, [&] { return c.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
#endif
    }

    // ── a terminal that stops acknowledging: skip ahead, never throttle ───
    {
        const std::string addr = address("slow");
        keep::Keeper k{keep::Options{.address = addr, .ring = 16u << 10, .linger_ms = -1}};
        Win slow = connect(k, addr, {"window=65536"});
        const thp::TabId t = open(&k, slow, lines(20000), 1);
        slow.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .have = 0, .formats = {"vt"}});   // and no ack
        // the program is never held back: it prints all of it, while the terminal is sent one window and no more
        const std::size_t total = printed(20000).size();
        const bool printed_all = until(k, slow, [&] {
            const auto* ts = slow.last<thp::Tabs>();
            return ts != nullptr && std::ranges::any_of(ts->list, [&](const thp::TabInfo& i) {
                return i.id == static_cast<std::uint64_t>(t) && (i.at >= total || i.state == thp::TabInfo::State::ended);
            });
        }, 20000);
        (void)until(k, slow, [] { return false; }, 200);
        ok(printed_all && slow.snapshots == 0 && !slow.out.empty() && slow.out.size() <= 65536,
           "keep/flow: a terminal that stops acking is sent its window and not a byte more, and no snapshot after snapshot; the program printed all 20000 lines meanwhile");
        if (!printed_all || slow.snapshots != 0 || slow.out.size() > 65536) std::printf("    (printed all %d, %d snapshots, %zu bytes of out)\n", printed_all ? 1 : 0, slow.snapshots, slow.out.size());
        // ...and its next ack brings the screen as it is now: one snapshot that skips what it missed (THP §7)
        slow.send(thp::Ack{.tab = t, .upto = slow.out.size()});
        const bool all = until(k, slow, [&] {
            return slow.snapshot && (slow.snap.data.data + slow.after).find("line 20000") != std::string::npos;
        }, 20000);
        ok(all && slow.snapshots >= 1,
           "keep/flow: ...its next ack brings a fresh snapshot that skips ahead to where the program is");
        if (all) {
            const toe::term::Model there = shown(slow.snap.data.data + slow.after, slow.snap.cols, slow.snap.rows);
            const toe::term::Model truth = shown(printed(20000), 80, 24);
            std::string a = text(there), b = text(truth);
            // the screen, exactly (history depth is each model's own cap)
            const auto tail = [](const std::string& s) { return s.substr(s.size() > 24 * 12 ? s.size() - 24 * 12 : 0); };
            ok(tail(a) == tail(b), "keep/flow: ...and what it shows after the skip is exactly the program's screen");
        }
        slow.send(thp::End{.tab = t});
        (void)until(k, slow, [&] { return slow.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
    }

    // ── lapped under a screen it never acked: not left standing for good ───────
    // A skip ahead is owed an ack before the next (§7). A program that runs
    // past that screen before any output could follow it leaves a terminal that
    // acks only output with nothing to ack: the tab stood still from then on,
    // whatever the program printed (hand through 0.6.2, another machine's tab
    // whose flood outran the link). A terminal heard from since it took all it
    // was sent is reading: it is skipped ahead again. One that says nothing is
    // sent nothing.
    {
        const std::string addr = address("lapped");
        keep::Keeper k{keep::Options{.address = addr, .ring = 16u << 10, .linger_ms = -1}};
        Win w = connect(k, addr, {"window=65536", "ping"});
        const thp::TabId t = open(&k, w, lines(400000000), 1);
        w.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .have = 0, .formats = {"vt"}});
        (void)until(k, w, [&] { return w.out.size() >= 65536; }, 5000);   // its window, and the program far past it
        (void)until(k, w, [] { return false; }, 100);
        w.send(thp::Ack{.tab = t, .upto = w.out.size()});
        const bool skipped = until(k, w, [&] { return w.snapshots >= 1; }, 5000);
        // it acks nothing from here on (a screen was never acked, and no output of its own may follow one run past)
        (void)until(k, w, [] { return false; }, 700);
        const int silent = w.snapshots;
        w.send(thp::Ping{.id = 7});
        const bool again = until(k, w, [&] { return w.snapshots > silent; }, 3000);
        ok(skipped && silent == 1 && again,
           "keep/flow: a terminal lapped under a screen it never acked is sent nothing while it says nothing, and the screen as it is now once it is heard from");
        if (!(skipped && silent == 1 && again)) std::printf("    (skipped %d, %d screens while silent, again %d)\n", skipped ? 1 : 0, silent, again ? 1 : 0);
        w.send(thp::End{.tab = t});
        (void)until(k, w, [&] { return w.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
    }

#if !MAYAG_OS_WINDOWS
    // ── upgrade in place: a real keeper process becomes a new binary ──────
    {
        const std::string addr = address("up");
        ok(keep::ensure(addr), "keep/upgrade: a keeper process is running");
        Win w = connect(addr);
        const thp::TabId t = open(nullptr, w, cat(), 1);
        w.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}});
        w.send(thp::In{.tab = t, .data = {"before-upgrade\r"}});
        (void)until(w, [&] { return w.out.find("before-upgrade") != std::string::npos; }, 5000);
        // a tab handed to a window, as the app takes them
        std::string why;
        auto h = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = addr}, &why);
        std::optional<Pty> p;
        std::string seen;
        if (h) {
            p.emplace(h->pty);
            seen = p->prelude();
            p->write("h-one\r");
            (void)read_until(*p, seen, "h-one");
        }
        const auto s0 = keep::status(addr);
        const auto t0 = Clock::now();
        const bool up = keep::request_upgrade(addr, &why);
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        const auto s1 = keep::status(addr);
        ok(up && s0 && s1 && s1->pid == s0->pid && s1->generation == s0->generation + 1 && s1->tabs.size() == 2,
           "keep/upgrade: `hand keep --upgrade` -- the same process, the next generation, both tabs");
        if (!up || !s1) std::printf("    (%s)\n", why.c_str());
        else std::printf("    (pid %u, generation %llu -> %llu, in %lld ms)\n", s1->pid, static_cast<unsigned long long>(s0->generation),
                         static_cast<unsigned long long>(s1->generation), static_cast<long long>(took));
        w.send(thp::In{.tab = t, .data = {"after-upgrade\r"}});
        ok(until(w, [&] { return w.out.find("after-upgrade") != std::string::npos; }, 5000),
           "keep/upgrade: ...the link opened before it carries on, mid-stream: the window never noticed");
        if (p) {
            p->write("h-two\r");
            ok(read_until(*p, seen, "h-two"), "keep/upgrade: ...a tab handed off before it still answers");
            p->end();
            p.reset();   // closed, not detached: the NEW image must end it
            bool gone = false;
            for (int i = 0; i < 150 && !gone; ++i) {
                const auto rows = kept::list(addr);
                gone = std::ranges::none_of(rows, [&](const kept::Row& r) { return r.id == h->tab; });
                if (!gone) mayag::pause_for(std::chrono::milliseconds(20));
            }
            ok(gone, "keep/upgrade: ...and the new image ends it when its window closes it (the handoff carried over)");
        }
        w.send(thp::End{.tab = t});
        (void)until(w, [&] { return w.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
    }

    // ── a binary that cannot take over is refused; nothing changes ────────
    {
        const std::string addr = address("refuse");
        const std::string falsebin = std::filesystem::exists("/bin/false") ? "/bin/false" : "/usr/bin/false";
        spawn_detached({self_exe(), "keep", "--address", addr, "--exe", falsebin});
        ok(keeper_up(addr), "keep/upgrade: a keeper pointed at a binary that is not hand");
        Win w = connect(addr);
        const thp::TabId t = open(nullptr, w, cat(), 1);
        w.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}});
        const auto s0 = keep::status(addr);
        std::string why;
        const bool up = keep::request_upgrade(addr, &why, 8000);
        const auto s1 = keep::status(addr);
        w.send(thp::In{.tab = t, .data = {"still-mine\r"}});
        ok(!up && s1 && s0 && s1->generation == s0->generation && !s1->refused.empty() &&
               until(w, [&] { return w.out.find("still-mine") != std::string::npos; }, 5000),
           "keep/upgrade: ...the dry run refuses it, and the running keeper carries on untouched");
        if (s1) std::printf("    (refused: %s)\n", s1->refused.c_str());
        w.send(thp::End{.tab = t});
        (void)until(w, [&] { return w.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
    }

    // ── a keeper process keeps its tabs on disk in a child of its own ─────────
    // A tab's file is its screen packed, a checksum of megabytes, a write and an
    // fsync: a turn of 61 ms with a busy disk (the median; the longest 658), on the one thread that serves every
    // link (a keeper's own log said so 1118 times in three hours), in which a tab of
    // another machine shown through it stood still. A keeper process forks: the
    // child, a copy of it as it stood, writes; the keeper goes on.
    {
        namespace fs = std::filesystem;
        const std::string addr = address("disk");
        const fs::path dir = fs::temp_directory_path() / ("hand-keep-child-" + std::to_string(self_pid()));
        std::error_code ec;
        fs::remove_all(dir, ec);
        const std::vector<std::string> keeper{self_exe(), "keep", "--address", addr, "--disk", dir.string(), "--no-auto-upgrade"};
        const bool sh = fs::exists("/bin/sh");   // (a shell is run again after a restart; another command is not)
        spawn_detached(keeper);
        const bool up = sh && keeper_up(addr);
        thp::TabId t = thp::TabId::none;
        const auto on_disk = [&] { return keep::disk::read_tab(dir.string(), static_cast<std::uint64_t>(t)); };
        /// The keeper at `addr` is gone (its socket answers nobody).
        const auto gone = [&] {
            for (int i = 0; i < 250; ++i) {
                if (!ipc::Conn::connect(addr).ok()) return true;
                mayag::pause_for(std::chrono::milliseconds(20));
            }
            return false;
        };
        bool first = false, resized = false, answers = false, killed = false;
        if (up) {
            Win w = connect(addr);
            t = open(nullptr, w, {"/bin/sh"}, 1);
            w.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"vt"}});
            w.send(thp::In{.tab = t, .data = {"echo first-$((40+2))\r"}});
            first = until(w, [&] { return w.out.find("first-42") != std::string::npos; }, 8000);
            // a new size is on disk two seconds on: by then with what it printed
            w.send(thp::Size{.tab = t, .cols = 100, .rows = 30});
            resized = until(w, [&] {
                const auto d = on_disk();
                const auto idx = keep::disk::read_index(dir.string());
                return d && d->cols == 100 && idx && std::ranges::find(idx->tabs, static_cast<std::uint64_t>(t)) != idx->tabs.end();
            }, 12000);
            // ...and the keeper answers all the while (it never waited for its child)
            w.send(thp::In{.tab = t, .data = {"echo still-$((40+3))\r"}});
            answers = until(w, [&] { return w.out.find("still-43") != std::string::npos; }, 5000);
            if (const auto st = keep::status(addr); st && st->pid > 1) killed = ::kill(static_cast<::pid_t>(st->pid), SIGKILL) == 0;
        }
        ok(up && first && resized && answers, "keep/disk: a keeper process writes a tab's file in a child of its own, and answers meanwhile");
        if (!(up && first && resized && answers)) std::printf("    (up %d, first %d, on disk at its new size %d, answers %d)\n", up, first, resized, answers);
        // killed outright: what its child wrote is whole, and the next keeper's
        bool listed = false, screen = false, ended = false;
        std::string said;
        if (killed && gone()) {
            spawn_detached(keeper);
            if (keeper_up(addr)) {
                Win w = connect(addr);
                const auto* ts = w.last<thp::Tabs>();
                if (ts != nullptr)
                    for (const auto& i : ts->list) said += "tab " + std::to_string(i.id) + " state " + std::to_string(static_cast<int>(i.state)) + " cols " + std::to_string(i.cols) + "; ";
                else said = "no listing";
                listed = ts != nullptr && ts->list.size() == 1 && ts->list[0].id == static_cast<std::uint64_t>(t) &&
                         ts->list[0].state == thp::TabInfo::State::restored && ts->list[0].cols == 100;
                w.send(thp::Attach{.tab = t, .cols = 100, .rows = 30, .formats = {"vt"}});
                screen = until(w, [&] { return w.snapshot && w.snap.data.data.find("first-42") != std::string::npos; }, 8000);
                if (!screen) said += w.snapshot ? "a screen without it" : "no screen";
                // ...and one that is told to go (the session ends) writes what it has
                // then itself, after its child: the last line too
                w.send(thp::In{.tab = t, .data = {"echo last-$((40+4))\r"}});
                const bool last = until(w, [&] { return w.out.find("last-44") != std::string::npos; }, 10000);
                if (const auto st = keep::status(addr); last && st && st->pid > 1 && ::kill(static_cast<::pid_t>(st->pid), SIGTERM) == 0 && gone()) {
                    const auto d = on_disk();
                    toe::term::Model m{toe::term::Config{}, toe::Extent{100, 30}};
                    ended = d && (d->pack.empty() || toe::term::unpack(m, d->pack));
                    if (ended) (void)toe::term::feed_output(m, d->tail);
                    ended = ended && text(m).find("last-44") != std::string::npos;
                }
            }
        }
        ok(listed && screen, "keep/disk: ...killed outright, the next keeper process has the tab as the child wrote it: restored, its size, its screen");
        if (!listed || !screen) std::printf("    (killed %d, listed %d, its screen %d: %s)\n", killed, listed, screen, said.c_str());
        ok(ended, "keep/disk: ...and told to go, a keeper process leaves what its tabs had that moment");
        fs::remove_all(dir, ec);
    }

    // ── a program that leaves without reading what it was given ──────────────
    // (megabytes down a pipe nobody reads any more is SIGPIPE at the writer, and
    // by default that ends it: this very process, were it so again)
    {
        const auto r = proc::run({self_exe(), "--version"}, std::string(4u << 20, 'x'), 15000);
        ok(r.started && r.code == 0 && !r.timed_out, "proc: a program that leaves without reading what it was given ends alone, not the one that ran it");
    }
    if (std::filesystem::exists("/bin/sh")) {
        using std::chrono::milliseconds;
        const auto sh = [](const char* line, std::string_view in = {}, int ms = 15000) { return proc::run({"/bin/sh", "-c", line}, in, ms); };
        const auto said = sh("cat; echo why >&2; exit 3", "heard");
        ok(said.started && said.code == 3 && said.out == "heard" && said.err == "why\n", "proc: what it was given, both its outputs and its code come through");
        // more each way than any pipe holds: whoever only wrote, or only read, would stand still
        const std::string much(4u << 20, 'x');
        const auto both = sh("cat", much);
        ok(both.code == 0 && !both.timed_out && both.out == much, "proc: megabytes in and out at once arrive whole");
        const auto t0 = proc::Clock::now();
        const auto late = sh("echo first; sleep 30", {}, 300);
        ok(late.started && late.timed_out && late.out == "first\n" && late.code == 128 + 9 && proc::Clock::now() - t0 < std::chrono::seconds(5),
           "proc: a program past its time is ended, and what it said is kept");
        // its outputs closed and still there: its time counts all the same
        const auto t1 = proc::Clock::now();
        const auto mute = sh("exec >&- 2>&-; sleep 30", {}, 300);
        ok(mute.timed_out && proc::Clock::now() - t1 < std::chrono::seconds(5), "proc: ...also one that has closed its outputs");
        const auto none = proc::run({"/nonexistent/hand-program"});
        ok(!none.started && none.code == 127, "proc: a program that is not there is said not to have started");

        if (const auto ch = proc::Channel::open({"/bin/sh"})) {
            const auto by = proc::Clock::now() + std::chrono::seconds(15);
            std::string line, got, rest;
            const bool asked = ch->write("echo one; echo note >&2; echo two\n", by) && ch->read_line(line, by) && ch->read_exact(4, got, by);
            ok(asked && line == "one" && got == "two\n", "proc: a program kept open answers one request");
            const bool again = ch->write("printf 'a b END'; echo\n", by) && ch->read_until("END", rest, by) && ch->read_line(line, by);
            ok(again && rest == "a b " && line.empty() && ch->err() == "note\n" && !ch->broken(), "proc: ...and the next, its stderr kept apart");
            const bool in_time = ch->write("sleep 30\n", by) && ch->read_line(line, proc::Clock::now() + milliseconds(200));
            ok(!in_time && ch->broken(), "proc: ...one that does not answer in time is out of step, and says so");
        } else ok(false, "proc: a program is kept open");
        if (const auto ch = proc::Channel::open({"/bin/sh", "-c", "exit 0"})) {
            const auto by = proc::Clock::now() + std::chrono::seconds(15);
            std::string line;
            const bool answered = ch->read_line(line, by);
            ok(!answered && !ch->write(much, by) && ch->broken() && proc::Clock::now() < by, "proc: ...and writing to one that has gone fails, and ends nobody");
        } else ok(false, "proc: a program that ends at once is kept open");
    }

    // ── `hand keep --open`: a tab with no window, there for the first that asks ─
    {
        const std::string addr = address("open");
        const auto r = proc::run({self_exe(), "keep", "--address", addr, "--open", "--", self_exe(), "--lines", "3"}, {}, 15000);
        const auto rows = kept::list(addr);
        ok(r.code == 0 && rows.size() == 1 && !rows.front().shown, "keep: `hand keep --open` starts a tab no window shows (and the keeper, if none ran)");
        if (std::filesystem::exists("/usr/bin/env")) {
            const auto pid = [](const std::string& said) { const auto at = said.find("pid "); return at == std::string::npos ? std::string{} : said.substr(at, said.find(' ', at + 4) - at); };
            const std::string said = pid(proc::run({self_exe(), "keep", "--address", addr, "--status"}, {}, 5000).out);
            const std::string heard = pid(proc::run({"/usr/bin/env", "HAND_KEEP_ADDRESS=" + addr, self_exe(), "keep", "--status"}, {}, 5000).out);
            ok(!said.empty() && heard == said, "keep: `hand keep` speaks to the keeper HAND_KEEP_ADDRESS names, as a window does");
        }
        if (!rows.empty()) {
            Win w = connect(addr);
            const thp::TabId t{rows.front().id};
            w.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"vt"}});
            ok(until(w, [&] { return (w.snap.data.data + w.after).find("line 3") != std::string::npos; }, 5000),
               "keep: ...and the window that opens it later has what it printed");
            w.send(thp::End{.tab = t});
            (void)until(w, [&] { return w.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
        }
    }

    // ── the binary is replaced on disk (a rebuild): the keeper becomes it ─
    {
        namespace fs = std::filesystem;
        const std::string addr = address("auto");
        const fs::path dir = fs::temp_directory_path() / ("hand-upgrade-" + std::to_string(self_pid()));
        std::error_code ec;
        fs::create_directories(dir, ec);
        const fs::path bin = dir / "hand";
        fs::copy_file(self_exe(), bin, fs::copy_options::overwrite_existing, ec);
        spawn_detached({bin.string(), "keep", "--address", addr});
        const bool upd = !ec && keeper_up(addr);
        Win w = connect(addr);
        const thp::TabId t = open(nullptr, w, cat(), 1);
        w.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"x-toe-pack-1"}});
        const auto s0 = keep::status(addr);
        // a new file at the same path -- a new inode, as a linker or a package manager writes it
        fs::copy_file(self_exe(), dir / "hand.new", fs::copy_options::overwrite_existing, ec);
        fs::rename(dir / "hand.new", bin, ec);
        std::optional<keep::Status> s1;
        const auto t0 = Clock::now();
        while (Clock::now() - t0 < std::chrono::seconds(15)) {
            s1 = keep::status(addr, 500);
            if (s1 && s0 && s1->generation > s0->generation) break;
            mayag::pause_for(std::chrono::milliseconds(100));
        }
        w.send(thp::In{.tab = t, .data = {"rebuilt-under-it\r"}});
        ok(upd && s0 && s1 && s1->generation == s0->generation + 1 && s1->pid == s0->pid &&
               until(w, [&] { return w.out.find("rebuilt-under-it") != std::string::npos; }, 5000),
           "keep/upgrade: its binary replaced on disk, the keeper becomes the new one by itself; the tab and link live on");
        if (s1 && s0)
            std::printf("    (generation %llu -> %llu, %lld ms after the new binary landed)\n", static_cast<unsigned long long>(s0->generation),
                        static_cast<unsigned long long>(s1->generation),
                        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()));
        w.send(thp::End{.tab = t});
        (void)until(w, [&] { return w.ended.contains(static_cast<std::uint64_t>(t)); }, 5000);
        fs::remove_all(dir, ec);
    }
    // ── a window's own pty: how the program ended, input it is slow to take, no keeper ──
    {
        const std::string addr = address("end");
        std::string why;
        auto h = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = "/bin/sh", .args = {"-c", "exit 7"}}, kept::Want{.address = addr}, &why);
        int code = -1;
        double ms = 0;
        if (h) {
            Pty p{h->pty};
            std::string out = p.prelude();
            (void)read_until(p, out, "(it never prints this)");   // until its EOF
            const auto t0 = Clock::now();
            while (code < 0 && ms < 3000) {
                code = p.reap();
                if (code < 0) mayag::pause_for(std::chrono::milliseconds(5));
                ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            }
        }
        ok(code == 7 && ms < 500, "keep: a kept program's exit status reaches the window, at once");
        if (code != 7 || ms >= 500) std::printf("    (code %d after %.0f ms; %s)\n", code, ms, why.c_str());
    }
    {   // a paste into a program that is busy: it waits, whole and in order, and holds nobody up
        Pty p{PtySpec{.cols = 80, .rows = 24, .shell = "/bin/sh", .args = {"-c", "stty raw -echo; echo ready; sleep 1; head -c 300005 | tail -c 5; echo; echo over"}}};
        std::string out;
        (void)read_until(p, out, "ready");
        const auto t0 = Clock::now();
        p.write(std::string(300000, 'x'));
        p.write("12345");
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        while (out.find("over") == std::string::npos && Clock::now() - t0 < std::chrono::seconds(8)) {   // (as fx/reader.cpp)
            (void)p.flush();
            if (!pty_read(p.fd(), out, 20)) break;
        }
        const bool whole = out.find("12345") != std::string::npos;
        ok(whole && ms < 500, "pty: a big paste into a busy program waits for it, whole, and the window does not");
        if (!whole || ms >= 500) std::printf("    (%.0f ms; \"%s\")\n", ms, out.substr(0, 200).c_str());
    }
    {   // the keeper killed under a window: its program runs on, and still hears a resize
        const std::string addr = address("gone");
        std::string why;
        auto h = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = addr}, &why);
        const auto st = keep::status(addr);
        winsize ws{};
        if (h && st && st->pid > 1) {
            Pty p{h->pty};
            (void)::kill(static_cast<::pid_t>(st->pid), SIGKILL);
            for (int i = 0; i < 200 && ws.ws_col != 132; ++i) {
                p.resize(132, 43);
                (void)::ioctl(p.fd(), TIOCGWINSZ, &ws);
                if (ws.ws_col != 132) mayag::pause_for(std::chrono::milliseconds(5));
            }
        }
        ok(ws.ws_col == 132 && ws.ws_row == 43, "keep: with the keeper gone, the window sizes the program's pty itself");
    }
    {   // the keeper stuck (stopped) under a window: a screen it can't take is not called saved
        const std::string addr = address("stuck");
        std::string why;
        auto h = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = addr}, &why);
        const auto st = keep::status(addr);
        bool first = false, second = true, third = false;
        double ms = 0;
        if (h && st && st->pid > 1) {
            Pty p{h->pty};
            (void)::kill(static_cast<::pid_t>(st->pid), SIGSTOP);
            first = p.checkpoint(p.origin(), std::string(4u << 20, 'x'));
            const auto t0 = Clock::now();
            p.drain(std::chrono::milliseconds(200));   // (as on quit: bounded)
            ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            second = p.checkpoint(p.origin(), "newer");
            (void)::kill(static_cast<::pid_t>(st->pid), SIGCONT);
            p.drain();
            third = p.checkpoint(p.origin(), "newer");
            p.end();
        }
        ok(first && !second && third && ms < 3000, "keep: behind a stuck keeper a screen is skipped and says so, and goes once it runs again");
        if (!first || second || !third || ms >= 3000) std::printf("    (%d %d %d, gave up after %.0f ms; %s)\n", first, second, third, ms, why.c_str());
    }
#endif
}

}  // namespace hand::cli::checks

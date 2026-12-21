// hand::cli::checks — places: another computer's tabs as this keeper's own
// (core/keep_relay.hpp; THP §11; docs/design/persistent-tabs.md §7).
//
// "dev" here is a second keeper in this process, reached the way ssh would
// reach it -- `hand keep --stdio` on the far side of a pipe -- so the whole
// path runs, minus only the network:
//
//   * reaching a place relays its tabs, marked with it; their screens and
//     history come over; keys go there and back
//   * a tab opens AT the place; sizes and ends go there
//   * the link drops: it comes back by itself and resumes exactly where it
//     was (no redraw); keys typed while it was down are not sent late
//   * the place restarts (a reboot): the old tabs end, the new ones appear
//   * ssh's password prompt reaches a window and its answer reaches ssh
//     (askpass), and a wrong one fails the way ssh does
//   * a window takes a place's tab like a local one (handoff), and an
//     upgrade in place carries the link to the place over: dev never notices

#include "suites.hpp"

#include <hand/core/ipc.hpp>
#include <hand/core/keep.hpp>
#include <hand/core/keep_wire.hpp>
#include <hand/core/kept.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/pty.hpp>

#include <toe/term/update.hpp>
#include <toe/thp/thp.hpp>

#include <mayag/core/target.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#if !MAYAG_OS_WINDOWS
#include <csignal>
#include <sys/types.h>
#endif

namespace hand::cli::checks {

namespace {

namespace thp = toe::thp;
namespace ext = keep::ext;
using Clock = std::chrono::steady_clock;

/// One terminal's end of a link (it reads hand's extension too).
struct Win {
    ipc::Conn conn;
    thp::Decoder<ext::Down> in;
    std::vector<ext::Down> got;
    std::map<std::uint64_t, std::string> out;   ///< tab -> every `out` byte (and `vt` snapshot), in order
    std::map<std::uint64_t, std::int32_t> ended;
    std::vector<ext::Prompt> prompts;

    template <class M>
    void send(const M& m) { (void)conn.send(thp::encode(m)); }
    void take() {
        (void)conn.flush();
        std::string bytes;
        if (conn.read(bytes) > 0) in.feed(bytes);
        while (auto m = in.next()) {
            if (const auto* o = std::get_if<thp::Out>(&*m)) out[static_cast<std::uint64_t>(o->tab)] += o->data.data;
            if (const auto* s = std::get_if<thp::Snapshot>(&*m); s && s->format == "vt") out[static_cast<std::uint64_t>(s->tab)] += s->data.data;
            if (const auto* e = std::get_if<thp::Ended>(&*m)) ended[static_cast<std::uint64_t>(e->tab)] = e->code;
            if (const auto* p = std::get_if<ext::Prompt>(&*m)) prompts.push_back(*p);
            got.push_back(std::move(*m));
        }
    }
    template <class M>
    [[nodiscard]] const M* last() const {
        for (auto it = got.rbegin(); it != got.rend(); ++it)
            if (const auto* m = std::get_if<M>(&*it)) return m;
        return nullptr;
    }
    [[nodiscard]] std::optional<ext::PlaceInfo> place(std::string_view name) const {
        if (const auto* p = last<ext::Places>())
            for (const auto& i : p->list)
                if (i.name == name) return i;
        return std::nullopt;
    }
    [[nodiscard]] std::vector<thp::TabInfo> tabs_at(std::string_view place) const {
        std::vector<thp::TabInfo> r;
        if (const auto* t = last<thp::Tabs>())
            for (const auto& i : t->list)
                if (i.place == place && i.state != thp::TabInfo::State::ended) r.push_back(i);
        return r;
    }
    [[nodiscard]] std::string seen(thp::TabId t) const {
        const auto it = out.find(static_cast<std::uint64_t>(t));
        return it == out.end() ? std::string{} : it->second;
    }
};

using Step = std::function<void()>;

/// Step the keepers in this process, read `ws`, until `done` or `ms`.
bool until(const Step& step, std::initializer_list<Win*> ws, const std::function<bool()>& done, int ms) {
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < end) {
        step();
        for (Win* w : ws) w->take();
        if (done()) return true;
    }
    return false;
}

Win hello(const std::string& addr, std::vector<std::string> caps = {std::string{ext::kCap}, "x-hand-prompt"}) {
    Win w;
    w.conn = ipc::Conn::connect(addr);
    w.send(thp::Hello{.who = "hand-test", .caps = std::move(caps)});
    return w;
}

std::string address(const char* name) {
    return ipc::keep_address(std::string{"keep-test-"} + name + "-" + std::to_string(self_pid()));
}
std::vector<std::string> cat() { return {self_exe(), "--cat"}; }
std::vector<std::string> lines(int n) { return {self_exe(), "--lines", std::to_string(n)}; }
/// What `ssh dev hand keep --stdio` amounts to, minus the network.
std::vector<std::string> stdio_to(const std::string& addr) { return {self_exe(), "keep", "--stdio", "--address", addr}; }

thp::TabId opened(const Win& w, std::uint32_t req) {
    for (const auto& m : w.got)
        if (const auto* o = std::get_if<thp::Opened>(&m); o && o->req == req) return o->tab;
    return thp::TabId::none;
}
bool has_opened(const Win& w, std::uint32_t req) {
    return std::ranges::any_of(w.got, [&](const ext::Down& m) {
        const auto* o = std::get_if<thp::Opened>(&m);
        return o != nullptr && o->req == req;
    });
}

std::string text_of(std::string_view bytes) {
    toe::term::Model m{toe::term::Config{}, toe::Extent{80, 24}};
    (void)toe::term::feed_output(m, bytes);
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

#if MAYAG_OS_LINUX
/// The process running `hand keep --stdio --address addr` (the relay's
/// command, as ssh would be): its pid, 0 when none.
pid_t bridge_pid(const std::string& addr) {
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator("/proc", ec)) {
        const std::string name = e.path().filename().string();
        if (name.empty() || !std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; })) continue;
        std::ifstream f(e.path() / "cmdline", std::ios::binary);
        std::string cmd((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (cmd.find("--stdio") != std::string::npos && cmd.find(addr) != std::string::npos) return static_cast<pid_t>(std::stoi(name));
    }
    return 0;
}
#endif

}  // namespace

void keep_places(Runtime& /*rt*/, mayag::Vec2 /*size*/, Check& ok) {
#if MAYAG_OS_WINDOWS
    ok(true, "keep/places: not on Windows yet (a socket pair per tab, fork+exec of ssh)");
#else
    using keep::Keeper;
    using keep::Options;
    using S = ext::PlaceInfo::State;

    // ── dev and here, both keepers in this process ─────────────────────────
    {
        const std::string raddr = address("dev"), laddr = address("here");
        auto dev = std::make_unique<Keeper>(Options{.address = raddr, .place = "dev", .ring = 64u << 10, .linger_ms = -1});
        Keeper here{Options{.address = laddr, .ring = 64u << 10, .linger_ms = -1}};
        const Step step = [&] {
            if (dev) (void)dev->step(1);
            (void)here.step(1);
        };
        // a tab already on dev, with history
        Win d = hello(raddr, {});
        (void)until(step, {&d}, [&] { return d.last<thp::Tabs>() != nullptr; }, 3000);
        d.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = lines(300)});
        (void)until(step, {&d}, [&] { return has_opened(d, 1); }, 5000);
        const thp::TabId r1 = opened(d, 1);
        for (int i = 0; i < 100; ++i) step();   // its 300 lines, to nobody

        Win w = hello(laddr);
        (void)until(step, {&w}, [&] { return w.last<thp::Tabs>() != nullptr; }, 3000);
        const auto* hi = w.last<thp::Hello>();
        ok(hi != nullptr && hi->cap("relay") && hi->cap(ext::kCap) && hi->cap("instance"),
           "keep/places: the keeper says it relays (caps relay, x-hand-place, instance)");
        const auto t0 = Clock::now();
        w.send(ext::Reach{.name = "dev", .argv = stdio_to(raddr)});
        const bool up = until(step, {&w, &d}, [&] {
            const auto p = w.place("dev");
            return p && p->state == S::up && !w.tabs_at("dev").empty();
        }, 10000);
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        ok(up, "keep/places: reaching dev relays its tab here, marked \"dev\"");
        if (up) std::printf("    (up, with its tabs listed, in %lld ms)\n", static_cast<long long>(took));
        else if (const auto p = w.place("dev")) std::printf("    (dev: state %d, %s)\n", static_cast<int>(p->state), p->detail.c_str());
        const thp::TabId l1 = up ? thp::TabId{w.tabs_at("dev").front().id} : thp::TabId::none;

        // its screen and history, here
        w.send(thp::Attach{.tab = l1, .cols = 80, .rows = 24, .formats = {"vt"}});
        const bool screen = until(step, {&w, &d}, [&] { return text_of(w.seen(l1)).find("line 300") != std::string::npos; }, 8000);
        const std::string txt = text_of(w.seen(l1));
        ok(screen && txt.find("line 1\n") != std::string::npos && txt.find("line 150\n") != std::string::npos,
           "keep/places: ...its screen and its history come over exactly");

        // keys there and back
        const auto k0 = Clock::now();
        w.send(thp::In{.tab = l1, .data = {"ping-dev\r"}});
        const bool echoed = until(step, {&w, &d}, [&] { return w.seen(l1).find("ping-dev") != std::string::npos; }, 5000);
        const auto rtt = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - k0).count();
        ok(echoed, "keep/places: ...keys typed here reach dev's program, and its answer comes back");
        if (echoed) std::printf("    (key to echo through the relay: %lld us)\n", static_cast<long long>(rtt));

        // a tab opened AT dev, sized there, ended there
        w.send(thp::Open{.req = 7, .cols = 80, .rows = 24, .argv = cat(), .place = "dev"});
        (void)until(step, {&w, &d}, [&] { return has_opened(w, 7); }, 5000);
        const thp::TabId l2 = opened(w, 7);
        ok(l2 != thp::TabId::none && dev->tabs() == 2, "keep/places: a tab opens at dev (open.place), and is this keeper's tab here");
        w.send(thp::Attach{.tab = l2, .cols = 80, .rows = 24, .formats = {"vt"}});
        w.send(thp::Size{.tab = l2, .cols = 101, .rows = 31});
        const auto dev_sized = [&] {
            Win look = hello(raddr, {});
            (void)until(step, {&look}, [&] { return look.last<thp::Tabs>() != nullptr; }, 2000);
            const auto* ts = look.last<thp::Tabs>();
            return ts != nullptr && std::ranges::any_of(ts->list, [](const thp::TabInfo& i) { return i.cols == 101 && i.rows == 31; });
        };
        bool sized = false;
        for (int i = 0; i < 20 && !sized; ++i) {
            for (int j = 0; j < 10; ++j) step();
            sized = dev_sized();
        }
        ok(sized, "keep/places: ...its size here is its size at dev");
        w.send(thp::End{.tab = l2});
        const bool ended2 = until(step, {&w, &d}, [&] {
            return dev->tabs() == 1 && std::ranges::none_of(w.tabs_at("dev"), [&](const thp::TabInfo& i) { return i.id == static_cast<std::uint64_t>(l2); });
        }, 8000);
        ok(ended2, "keep/places: ...and closing it here ends its program at dev");

#if MAYAG_OS_LINUX
        // ── the link drops: back by itself, exactly where it was ───────────
        {
            const pid_t b = bridge_pid(raddr);
            const std::size_t before = w.seen(l1).size();
            if (b > 0) (void)::kill(b, SIGKILL);
            const bool down = until(step, {&w, &d}, [&] {
                const auto p = w.place("dev");
                return p && p->state == S::retrying;
            }, 5000);
            // while it is down: dev's program prints (typed at dev directly),
            // and a key typed here must not arrive late
            d.send(thp::Attach{.tab = r1, .cols = 80, .rows = 24, .formats = {"vt"}});
            d.send(thp::In{.tab = r1, .data = {"while-away\r"}});
            w.send(thp::In{.tab = l1, .data = {"lost-key\r"}});
            for (int i = 0; i < 50; ++i) {
                step();
                d.take();
                w.take();
            }
            d.send(thp::Detach{.tab = r1});
            const bool back = until(step, {&w, &d}, [&] {
                const auto p = w.place("dev");
                return p && p->state == S::up && w.seen(l1).find("while-away") != std::string::npos;
            }, 10000);
            ok(b > 0 && down && back, "keep/places: the link to dev dropped; it came back by itself, and what dev printed meanwhile arrived");
            for (int i = 0; i < 50; ++i) step(), w.take(), d.take();
            const std::string since = w.seen(l1).substr(before);
            ok(back && since.find("\x1b" "c") == std::string::npos,
               "keep/places: ...resumed from the exact byte: no reset, no redraw");
            ok(back && since.find("lost-key") == std::string::npos,
               "keep/places: ...and a key typed while it was down was not sent late");
        }
#endif

        // ── dev restarts (a reboot): its old tabs end, its new ones appear ──
        {
            dev.reset();   // the keeper and its programs are gone
            const bool dropped = until(step, {&w}, [&] {
                const auto p = w.place("dev");
                return p && p->state != S::up;
            }, 5000);
            dev = std::make_unique<Keeper>(Options{.address = raddr, .place = "dev", .ring = 64u << 10, .linger_ms = -1});
            Win d2 = hello(raddr, {});
            (void)until(step, {&d2}, [&] { return d2.last<thp::Tabs>() != nullptr; }, 3000);
            d2.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = lines(3)});
            (void)until(step, {&d2}, [&] { return has_opened(d2, 1); }, 5000);
            const bool renewed = until(step, {&w, &d2}, [&] {
                const auto p = w.place("dev");
                const auto ts = w.tabs_at("dev");
                return p && p->state == S::up && w.ended.contains(static_cast<std::uint64_t>(l1)) && ts.size() == 1 &&
                       ts.front().id != static_cast<std::uint64_t>(l1);
            }, 15000);
            ok(dropped && renewed, "keep/places: dev restarted: its old tab ends here, its new one appears (THP instance)");
            if (!renewed) {
                const auto p = w.place("dev");
                std::printf("    (dropped %d; dev %d '%s'; old tab ended %d; dev tabs here %zu)\n", dropped ? 1 : 0, p ? static_cast<int>(p->state) : -1,
                            p ? p->detail.c_str() : "", w.ended.contains(static_cast<std::uint64_t>(l1)) ? 1 : 0, w.tabs_at("dev").size());
            }
        }

        // ── a command that does not speak THP: failed, and why ─────────────
        w.send(ext::Reach{.name = "nowhere", .argv = lines(1)});
        const bool failed = until(step, {&w}, [&] {
            const auto p = w.place("nowhere");
            return p && p->state == S::failed;
        }, 5000);
        ok(failed && !w.place("nowhere")->detail.empty(), "keep/places: a place that is not a THP host fails, with a reason");

        // ── leave: the place goes, its tabs end here ───────────────────────
        w.send(ext::Leave{.name = "dev"});
        w.send(ext::Leave{.name = "nowhere"});
        const bool left = until(step, {&w}, [&] { return !w.place("dev") && w.tabs_at("dev").empty(); }, 5000);
        ok(left && dev->tabs() == 1, "keep/places: leaving dev ends its tabs here; at dev they live on");
    }

    // ── ssh's questions: askpass, through the keeper, to a window ──────────
    {
        const std::string raddr = address("dev2"), laddr = address("here2");
        Keeper dev{Options{.address = raddr, .place = "dev2", .linger_ms = -1}};
        Keeper here{Options{.address = laddr, .linger_ms = -1}};
        const Step step = [&] {
            (void)dev.step(1);
            (void)here.step(1);
        };
        Win w = hello(laddr);
        (void)until(step, {&w}, [&] { return w.last<thp::Tabs>() != nullptr; }, 3000);
        const std::vector<std::string> fake{self_exe(), "--fake-ssh", raddr};
        w.send(ext::Reach{.name = "dev2", .argv = fake});
        const auto asked = [&] { return std::ranges::any_of(w.prompts, [](const ext::Prompt& p) { return p.done == 0; }); };
        const bool q1 = until(step, {&w}, asked, 8000);
        const ext::Prompt p1 = q1 ? *std::ranges::find_if(w.prompts, [](const ext::Prompt& p) { return p.done == 0; }) : ext::Prompt{};
        ok(q1 && p1.place == "dev2" && p1.text.find("password") != std::string::npos && p1.kind == ext::Asking::secret,
           "keep/places: ssh's password prompt reaches the window (askpass -> keeper -> prompt), as a secret");
        w.prompts.clear();
        w.send(ext::Answer{.id = p1.id, .text = "open"});
        const bool refused = until(step, {&w}, [&] {
            const auto p = w.place("dev2");
            return p && p->state == S::failed;
        }, 8000);
        ok(refused && w.place("dev2")->detail.find("Permission denied") != std::string::npos,
           "keep/places: ...a wrong answer fails it with ssh's own words");
        w.send(ext::Reach{.name = "dev2"});   // try again, same recipe
        const bool q2 = until(step, {&w}, asked, 8000);
        const ext::Prompt p2 = q2 ? *std::ranges::find_if(w.prompts, [](const ext::Prompt& p) { return p.done == 0; }) : ext::Prompt{};
        w.send(ext::Answer{.id = p2.id, .text = "sesame"});
        const bool in = until(step, {&w}, [&] {
            const auto p = w.place("dev2");
            return p && p->state == S::up;
        }, 8000);
        const bool put_away = std::ranges::any_of(w.prompts, [&](const ext::Prompt& p) { return p.id == p2.id && p.done == 1; });
        ok(q2 && in && put_away, "keep/places: ...the right one lets it in, and every window puts the prompt away");
        w.send(ext::Leave{.name = "dev2"});
        (void)until(step, {&w}, [&] { return !w.place("dev2"); }, 3000);
    }

    // ── a keeper process: handoff to a window, and an upgrade in place ────
    {
        const std::string raddr = address("dev3"), laddr = address("here3");
        Keeper dev{Options{.address = raddr, .place = "dev3", .linger_ms = -1}};
        const Step step = [&] { (void)dev.step(1); };
        Win d = hello(raddr, {});
        (void)until(step, {&d}, [&] { return d.last<thp::Tabs>() != nullptr; }, 3000);
        d.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = cat()});
        (void)until(step, {&d}, [&] { return has_opened(d, 1); }, 5000);

        ok(keep::ensure(laddr), "keep/places: a keeper process (here)");
        Win w = hello(laddr);
        w.send(ext::Reach{.name = "dev3", .argv = stdio_to(raddr)});
        const bool up = until(step, {&w, &d}, [&] {
            const auto p = w.place("dev3");
            return p && p->state == S::up && !w.tabs_at("dev3").empty();
        }, 10000);
        const thp::TabId l1 = up ? thp::TabId{w.tabs_at("dev3").front().id} : thp::TabId::none;

        // a window takes it as the app does: the keeper hands over the tab's socket
        std::string why;
        auto h = up ? kept::attach(static_cast<std::uint64_t>(l1), 80, 24, kept::kNothing, kept::Want{.address = laddr}, &why)
                    : std::nullopt;
        std::optional<Pty> p;
        std::string seen;
        const auto read_for = [&](std::string_view what) {
            const auto end = Clock::now() + std::chrono::seconds(8);
            while (seen.find(what) == std::string::npos && Clock::now() < end) {
                step();
                d.take();
                std::string got;
                (void)pty_read(p->fd(), got, 2);
                p->tee(got);
                seen += got;
            }
            return seen.find(what) != std::string::npos;
        };
        if (h) {
            p.emplace(h->pty);
            seen = p->prelude();
            p->write("handed-dev\r");
        }
        ok(h && read_for("handed-dev"), "keep/places: a window takes a place's tab like a local one (handoff) and talks to dev through it");
        if (!h) std::printf("    (%s)\n", why.c_str());

        // the keeper here becomes a new binary: the link to dev carries over
        const std::size_t links0 = dev.links();
        const auto s0 = keep::status(laddr);
        const bool upgraded = keep::request_upgrade(laddr, &why);
        const auto s1 = keep::status(laddr);
        const bool still = s1 && std::ranges::any_of(s1->places, [](const keep::Status::Place& x) { return x.name == "dev3" && x.state == 1; });
        if (p) p->write("after-upgrade\r");
        const bool talks = p && read_for("after-upgrade");
        for (int i = 0; i < 20; ++i) step();
        ok(upgraded && s0 && s1 && s1->generation == s0->generation + 1 && still && talks && dev.links() == links0,
           "keep/places: an upgrade in place carries the link to dev over: dev never noticed, the handed tab still talks");
        if (!upgraded) std::printf("    (%s)\n", why.c_str());
        if (p) {
            p.reset();   // detach: the tab stays (at dev, and relayed here)
        }
        w.send(ext::Leave{.name = "dev3"});
        w.send(thp::Bye{});
        (void)until(step, {&w, &d}, [] { return false; }, 200);
    }

    // ── throughput: dev and here as processes, a window reading the socket ─
    {
        const std::string raddr = address("dev4"), laddr = address("here4");
        const bool both = keep::ensure(raddr) && keep::ensure(laddr);
        Win w = hello(laddr);
        const Step none = [&] {   // nothing to step here: wait on the link
            (void)w.conn.flush();
            std::string b;
            if (w.conn.read_wait(b, 5) > 0) w.in.feed(b);
        };
        w.send(ext::Reach{.name = "dev4", .argv = stdio_to(raddr)});
        const bool up = until(none, {&w}, [&] {
            const auto p = w.place("dev4");
            return p && p->state == S::up;
        }, 10000);
        constexpr int kLines = 200000;
        std::string why;
        std::optional<kept::Taken> h;
        if (both && up) h = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--lines", std::to_string(kLines)}},
                                       kept::Want{.address = laddr, .place = "dev4"}, &why);
        std::size_t bytes = 0;
        bool all = false;
        const auto t0 = Clock::now();
        auto t1 = t0;
        if (h) {
            Pty p{h->pty};
            std::string tail = p.prelude();
            bytes = tail.size();
            const std::string last = "line " + std::to_string(kLines) + "\r";   // (the tty makes its \r\n \r\r\n)
            const auto end = Clock::now() + std::chrono::seconds(30);
            while (!all && Clock::now() < end) {
                std::string got;
                if (!pty_read(p.fd(), got, 50)) break;
                p.tee(got);
                bytes += got.size();
                tail += got;
                if (tail.size() > 64) tail.erase(0, tail.size() - 64);
                all = tail.find(last) != std::string::npos;
            }
            t1 = Clock::now();
            // a key, there and back: the window's socket -> here -> bridge -> dev's pty, and its echo home
            std::string echo;
            const auto k0 = Clock::now();
            p.write("k");
            while (echo.find('k') == std::string::npos && Clock::now() - k0 < std::chrono::seconds(5)) {
                std::string got;
                if (!pty_read(p.fd(), got, 50)) break;
                p.tee(got);
                echo += got;
            }
            const auto rtt = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - k0).count();
            ok(echo.find('k') != std::string::npos, "keep/places: a key typed into dev's flooded tab echoes back from dev");
            std::printf("    (key to echo, through both keepers and the bridge: %lld us)\n", static_cast<long long>(rtt));
            p.end();
        }
        const double secs = std::chrono::duration<double>(t1 - t0).count();
        ok(all, "keep/places: a flood at dev arrives whole in a window here, through ssh's pipe and both keepers");
        if (all) std::printf("    (%.1f MB in %.0f ms: %.0f MB/s, dev -> bridge -> relay -> the window's socket)\n", static_cast<double>(bytes) / 1e6,
                             secs * 1e3, static_cast<double>(bytes) / 1e6 / secs);
        else if (!h) std::printf("    (%s)\n", why.c_str());
        else {
            w.take();
            const auto pl = w.place("dev4");
            std::printf("    (%zu bytes arrived in %.0f ms; dev4 %d '%s')\n", bytes, secs * 1e3, pl ? static_cast<int>(pl->state) : -1,
                        pl ? pl->detail.c_str() : "");
        }
        w.send(ext::Leave{.name = "dev4"});
        w.send(thp::Bye{});
        (void)until(none, {&w}, [] { return false; }, 100);
        // the tab lives on at dev4 by design (leaving is not ending): end it
        // there, so dev4's keeper has nothing left and lingers out
        Win dv = hello(raddr, {});
        const Step wait_dv = [&] {
            (void)dv.conn.flush();
            std::string b;
            if (dv.conn.read_wait(b, 5) > 0) dv.in.feed(b);
        };
        (void)until(wait_dv, {&dv}, [&] { return dv.last<thp::Tabs>() != nullptr; }, 3000);
        if (const auto* ts = dv.last<thp::Tabs>())
            for (const auto& i : ts->list) dv.send(thp::End{.tab = thp::TabId{i.id}});
        (void)until(wait_dv, {&dv}, [&] {
            const auto* ts = dv.last<thp::Tabs>();
            return ts != nullptr && ts->list.empty();
        }, 5000);
        dv.send(thp::Bye{});
        (void)dv.conn.flush();
    }
#endif
}

}  // namespace hand::cli::checks

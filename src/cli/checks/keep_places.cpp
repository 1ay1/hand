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
#include "thp_win.hpp"

#include <hand/core/ipc.hpp>
#include <hand/core/keep.hpp>
#include <hand/core/keep_wire.hpp>
#include <hand/core/kept.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>
#include <hand/core/pty.hpp>

#include <toe/term/pack.hpp>
#include <toe/term/snapshot.hpp>
#include <toe/term/update.hpp>
#include <toe/thp/thp.hpp>

#include <mayag/core/os.hpp>
#include <mayag/core/scope.hpp>
#include <mayag/core/sync.hpp>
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
#include <variant>
#include <vector>

#if !MAYAG_OS_WINDOWS
#include <csignal>
#include <sys/types.h>
#endif

namespace hand::cli::checks {

namespace {

using namespace thpw;

std::string address(const char* name) {
    return ipc::keep_address(std::string{"keep-test-"} + name + "-" + std::to_string(self_pid()));
}
std::vector<std::string> cat() { return {self_exe(), "--cat"}; }
std::vector<std::string> lines(int n) { return {self_exe(), "--lines", std::to_string(n)}; }
/// What `ssh dev hand keep --stdio` amounts to, minus the network.
std::vector<std::string> stdio_to(const std::string& addr) { return {self_exe(), "keep", "--stdio", "--address", addr}; }

/// The answer to look `req`, once `w` has it.
const ext::Peeked* peeked(const Win& w, std::uint32_t req) {
    for (const auto& m : w.got)
        if (const auto* p = std::get_if<ext::Peeked>(&m); p != nullptr && p->req == req) return p;
    return nullptr;
}
/// What a pack's screen (and any history it holds) says, as plain text.
std::string pack_text(const std::string& pack, int cols, int rows) {
    if (pack.empty() || cols <= 0 || rows <= 0) return {};
    toe::term::Model m{toe::term::Config{}, toe::Extent{cols, rows}};
    if (!toe::term::unpack(m, pack)) return "(not a pack)";
    const auto& s = m.screen;
    std::string t;
    for (std::int64_t r = 0, n = s.total_rows(); r < n; ++r) {
        std::string line;
        for (const auto& c : s.abs_row_cells(r)) line.push_back(c.cp > 0 && c.cp < 0x80 ? static_cast<char>(c.cp) : ' ');
        while (!line.empty() && line.back() == ' ') line.pop_back();
        t += line;
        t += '\n';
    }
    return t;
}

/// The process running `hand keep --stdio --address addr` (the relay's
/// command, as ssh would be): its pid, 0 when none.
[[maybe_unused]] pid_t bridge_pid(const std::vector<pid_t>& pids, const std::string& addr) {
    for (const pid_t p : pids) {
        const auto argv = proc_argv(p);   // empty when it has ended, or is another user's
        const auto has = [&](const std::string& what) {
            return std::ranges::any_of(argv, [&](const std::string& a) { return a.find(what) != std::string::npos; });
        };
        if (has("--stdio") && has(addr)) return p;
    }
    return 0;
}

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
        ok(hi != nullptr && !hi->place.empty() && hi->place == proc::host_name().substr(0, 64), "keep/places: ...and what its computer is called");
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
        {   // whose it is: dev's keeper by the name it gives itself, and the tab by dev's own id
            const auto* its = d.last<thp::Hello>();
            const std::pair ids{static_cast<std::uint64_t>(l1), static_cast<std::uint64_t>(r1)};
            const bool said = up && its != nullptr && until(step, {&w, &d}, [&] {
                const auto p = w.place("dev");
                return p && std::ranges::find(p->runs, ids) != p->runs.end();
            }, 3000);
            ok(said && !w.place("dev")->instance.empty() && w.place("dev")->instance == its->cap("instance"), "keep/places: ...and says whose it is: dev's instance, and the tab's id there");
        }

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
        {   // a look at it (ext peek) from another window here: its screen as it is now, nothing taken
            Win v = hello(laddr, {std::string{ext::kPeekCap}});
            (void)until(step, {&v, &w, &d}, [&] { return v.last<thp::Tabs>() != nullptr; }, 3000);
            const bool says = v.last<thp::Hello>() != nullptr && v.last<thp::Hello>()->cap(ext::kPeekCap).has_value();
            const auto t_p = Clock::now();
            v.send(ext::Peek{.req = 7, .tab = static_cast<std::uint64_t>(l1)});
            const bool got = until(step, {&v, &w, &d}, [&] { return peeked(v, 7) != nullptr; }, 5000);
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t_p).count();
            const ext::Peeked first = got ? *peeked(v, 7) : ext::Peeked{};
            const std::string scr = pack_text(first.data.data, first.cols, first.rows);
            ok(says && got && first.state == ext::Peeked::State::screen && first.tab == static_cast<std::uint64_t>(l1) && first.cols == 80 &&
                   first.rows == 24 && scr.find("ping-dev") != std::string::npos && scr.find("line 300") != std::string::npos,
               "keep/peek: a look at a tab on dev, through this keeper: its screen as it is now");
            if (got) std::printf("    (%lld us, %zu bytes: the screen alone, no history)\n", static_cast<long long>(us), first.data.data.size());
            else std::printf("    (no answer)\n");
            ok(got && first.data.data.size() < 16000 && scr.find("line 150\n") == std::string::npos, "keep/peek: ...the screen alone: a few KB, whatever its history");
            v.send(ext::Peek{.req = 8, .tab = static_cast<std::uint64_t>(l1), .have = first.at});
            const bool again = until(step, {&v, &w, &d}, [&] { return peeked(v, 8) != nullptr; }, 5000);
            ok(again && peeked(v, 8)->state == ext::Peeked::State::same && peeked(v, 8)->data.data.empty(), "keep/peek: ...nothing printed since: the next look says so in a few bytes");
            // it prints: the next look has it, and the window that shows it was never disturbed
            w.send(thp::In{.tab = l1, .data = {"peek-again\r"}});
            (void)until(step, {&v, &w, &d}, [&] { return w.seen(l1).find("peek-again") != std::string::npos; }, 5000);
            v.send(ext::Peek{.req = 9, .tab = static_cast<std::uint64_t>(l1), .have = first.at});
            const bool fresh = until(step, {&v, &w, &d}, [&] { return peeked(v, 9) != nullptr; }, 5000);
            const auto shown = w.tabs_at("dev");
            ok(fresh && pack_text(peeked(v, 9)->data.data, 80, 24).find("peek-again") != std::string::npos && peeked(v, 9)->at > first.at &&
                   shown.size() == 1 && shown.front().state == thp::TabInfo::State::shown && shown.front().cols == 80 &&
                   std::ranges::none_of(w.got, [](const ext::Down& m) { return std::holds_alternative<ext::Yield>(m); }),
               "keep/peek: ...what it printed since is in the next one; the window that shows it keeps it, its size untouched, unasked");
            // a look that waits: held while the screen is as the asker has it, answered the moment it prints
            const std::uint64_t at9 = fresh ? peeked(v, 9)->at : 0;
            v.send(ext::Peek{.req = 20, .tab = static_cast<std::uint64_t>(l1), .have = at9, .wait = 1});
            const bool held = fresh && !until(step, {&v, &w, &d}, [&] { return peeked(v, 20) != nullptr; }, 120);
            const auto t_h = Clock::now();
            w.send(thp::In{.tab = l1, .data = {"held-look\r"}});
            const bool pushed = until(step, {&v, &w, &d}, [&] { return peeked(v, 20) != nullptr; }, 3000);
            const auto push_us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t_h).count();
            ok(held && pushed && peeked(v, 20)->state == ext::Peeked::State::screen && peeked(v, 20)->at > at9,
               "keep/peek: a look that waits is held while nothing prints, and answered the moment something does (no polling)");
            if (pushed) std::printf("    (key typed here -> the watcher's new screen: %lld us, through both keepers)\n", static_cast<long long>(push_us));
            (void)until(step, {&v, &w, &d}, [&] { return w.seen(l1).find("held-look\r\nheld-look") != std::string::npos; }, 3000);
            // dev's own keeper, of its own tab (which this keeper's link shows)
            d.send(ext::Peek{.req = 3, .tab = static_cast<std::uint64_t>(r1)});
            const bool own = until(step, {&v, &w, &d}, [&] { return peeked(d, 3) != nullptr; }, 5000);
            ok(own && peeked(d, 3)->state == ext::Peeked::State::screen && pack_text(peeked(d, 3)->data.data, 80, 24).find("peek-again") != std::string::npos,
               "keep/peek: ...and a look at dev itself, of a tab another link shows, says the same");
            v.send(ext::Peek{.req = 10, .tab = 424242});
            const bool no = until(step, {&v, &w, &d}, [&] { return peeked(v, 10) != nullptr; }, 5000);
            ok(no && peeked(v, 10)->state == ext::Peeked::State::none && !peeked(v, 10)->why.empty(), "keep/peek: a look at a tab that is not there is answered: none, and why");
            // a window that asks a thousand times: asked again before its answer, the look on its way is the new one's
            for (std::uint32_t i = 0; i < 1000; ++i) v.send(ext::Peek{.req = 100 + i, .tab = static_cast<std::uint64_t>(l1), .have = at9});
            const bool all = until(step, {&v, &w, &d}, [&] { return peeked(v, 1099) != nullptr; }, 10000);
            w.send(thp::In{.tab = l1, .data = {"still-here\r"}});
            ok(all && until(step, {&v, &w, &d}, [&] { return w.seen(l1).find("still-here") != std::string::npos; }, 5000),
               "keep/peek: a thousand looks in a row: one is on its way to dev at a time, the last is answered, and the tab goes on");
        }
        {   // a glance at every tab (kept::watch_glances, the tabs page's rows): each one's screen once, then only what printed
            std::map<std::uint64_t, int> seen;
            std::string last;
            int waits = 0, before = -1;
            const auto by = Clock::now() + std::chrono::seconds(8);
            const std::uint64_t t1 = static_cast<std::uint64_t>(l1);
            (void)until(step, {&w, &d}, [&] { return w.seen(l1).find("still-here\r\nstill-here") != std::string::npos; }, 3000);
            kept::watch_glances(
                laddr,
                [&](std::intptr_t, int) {
                    (void)until(step, {&w, &d}, [] { return false; }, 10);
                    if (before < 0 && seen.contains(t1) && ++waits > 40) {   // several rounds on: it stayed as it was
                        before = seen[t1];
                        w.send(thp::In{.tab = l1, .data = {"glance-me\r"}});
                    }
                    return Clock::now() < by && last.find("glance-me\nglance-me") == std::string::npos;
                },
                [&](std::uint64_t tab, const kept::Look& l) {
                    ++seen[tab];
                    if (tab == t1) last = pack_text(l.pack, l.cols, l.rows);
                },
                50);
            ok(before == 1 && seen[t1] >= 2 && seen[t1] <= 4 && last.find("glance-me\nglance-me") != std::string::npos,
               "keep/peek: a glance at every tab: each one's screen once, nothing while it stays as it was, and again when it has printed");
            if (before != 1 || seen[t1] < 2) std::printf("    (before %d, seen %d, waits %d)\n", before, seen[t1], waits);
            {   // several askers here, one tab there: dev knows this keeper as one link, whose next look at a tab replaces the one it held
                using PS = ext::Peeked::State;
                Win a = hello(laddr, {std::string{ext::kPeekCap}}), b = hello(laddr, {std::string{ext::kPeekCap}}), c = hello(laddr, {std::string{ext::kPeekCap}});
                a.send(ext::Peek{.req = 1, .tab = t1});
                const bool first = until(step, {&a, &b, &c, &w, &d}, [&] { return peeked(a, 1) != nullptr; }, 5000) && peeked(a, 1)->state == PS::screen;
                const std::uint64_t at1 = first ? peeked(a, 1)->at : 0;
                a.send(ext::Peek{.req = 2, .tab = t1, .have = at1, .wait = 1});
                b.send(ext::Peek{.req = 2, .tab = t1, .have = at1, .wait = 1});
                (void)until(step, {&a, &b, &c, &w, &d}, [] { return false; }, 80);
                const bool held = peeked(a, 2) == nullptr && peeked(b, 2) == nullptr;
                // one that has it too and would not wait: answered here, dev is not asked
                c.send(ext::Peek{.req = 1, .tab = t1, .have = at1});
                const bool same = until(step, {&a, &b, &c, &w, &d}, [&] { return peeked(c, 1) != nullptr; }, 3000) && peeked(c, 1)->state == PS::same && peeked(a, 2) == nullptr;
                // one that has nothing of it: its screen, and the two that wait hear theirs still stands (not left waiting on a look dev forgot)
                c.send(ext::Peek{.req = 2, .tab = t1});
                const bool fresh = until(step, {&a, &b, &c, &w, &d}, [&] { return peeked(c, 2) != nullptr && peeked(a, 2) != nullptr && peeked(b, 2) != nullptr; }, 3000) &&
                                   peeked(c, 2)->state == PS::screen && peeked(a, 2)->state == PS::same && peeked(b, 2)->state == PS::same;
                ok(first && held && same && fresh, "keep/peek: several askers here of one tab there share one look at dev: none undoes another's");
                if (!(first && held && same && fresh)) std::printf("    (first %d held %d same %d fresh %d)\n", first, held, same, fresh);
                a.send(ext::Peek{.req = 3, .tab = t1, .have = at1, .wait = 1});
                b.send(ext::Peek{.req = 3, .tab = t1, .have = at1, .wait = 1});
                (void)until(step, {&a, &b, &c, &w, &d}, [] { return false; }, 50);
                w.send(thp::In{.tab = l1, .data = {"both-hear\r"}});
                const bool both = until(step, {&a, &b, &c, &w, &d}, [&] { return peeked(a, 3) != nullptr && peeked(b, 3) != nullptr; }, 3000) &&
                                  peeked(a, 3)->state == PS::screen && peeked(b, 3)->state == PS::screen && peeked(a, 3)->at > at1;
                ok(both, "keep/peek: ...two windows here that wait on it both see it print");
                (void)until(step, {&w, &d}, [&] { return w.seen(l1).find("both-hear\r\nboth-hear") != std::string::npos; }, 3000);
            }
            // more tabs glanced at than previews are kept: one that stayed as it was still answers in a few bytes
            const std::string gaddr = address("glance");
            Keeper many{Options{.address = gaddr, .ring = 64u << 10, .linger_ms = -1}};
            const Step gstep = [&] { (void)many.step(1); };
            Win g = hello(gaddr, {std::string{ext::kPeekCap}});
            std::vector<thp::TabId> ids;
            for (std::uint32_t i = 0; i < 10; ++i) {
                g.send(thp::Open{.req = 500 + i, .cols = 80, .rows = 24, .argv = cat()});
                (void)until(gstep, {&g}, [&] { return has_opened(g, 500 + i); }, 5000);
                ids.push_back(opened(g, 500 + i));
            }
            std::vector<std::uint64_t> ats;
            bool looked = true;
            for (std::uint32_t i = 0; i < 10; ++i) {
                g.send(ext::Peek{.req = 600 + i, .tab = static_cast<std::uint64_t>(ids[i])});
                looked = until(gstep, {&g}, [&] { return peeked(g, 600 + i) != nullptr; }, 5000) && peeked(g, 600 + i)->state == ext::Peeked::State::screen && looked;
                ats.push_back(looked ? peeked(g, 600 + i)->at : 0);
            }
            bool cheap = looked;
            for (std::uint32_t i = 0; i < 10 && cheap; ++i) {
                g.send(ext::Peek{.req = 700 + i, .tab = static_cast<std::uint64_t>(ids[i]), .have = ats[i]});
                cheap = until(gstep, {&g}, [&] { return peeked(g, 700 + i) != nullptr; }, 5000) && peeked(g, 700 + i)->state == ext::Peeked::State::same;
            }
            ok(looked && cheap, "keep/peek: ...ten tabs glanced at, fewer previews kept: each that stayed as it was says so in a few bytes");
            for (const thp::TabId id : ids) g.send(thp::End{.tab = id});
            (void)until(gstep, {&g}, [&] { return many.tabs() == 0; }, 5000);
        }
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

        // ── the link drops: back by itself, exactly where it was ───────────
        if (const auto pids = proc_ids(); !pids.empty()) {   // (an OS that lists none: nothing to cut the link with)
            const pid_t b = bridge_pid(pids, raddr);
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

    // ── restarts with disks (THP §6.1, §11): nothing a reboot can take ─────
    {
        namespace fs = std::filesystem;
        const std::string raddr = address("devd"), laddr = address("hered");
        const fs::path ddisk = fs::temp_directory_path() / ("hand-places-dev-" + std::to_string(self_pid()));
        const fs::path hdisk = fs::temp_directory_path() / ("hand-places-here-" + std::to_string(self_pid()));
        std::error_code ec;
        fs::remove_all(ddisk, ec);
        fs::remove_all(hdisk, ec);
        const auto dev_opts = [&] { return Options{.address = raddr, .place = "devd", .ring = 64u << 10, .linger_ms = -1, .disk = ddisk.string()}; };
        const auto here_opts = [&] { return Options{.address = laddr, .ring = 64u << 10, .linger_ms = -1, .disk = hdisk.string()}; };
        auto dev = std::make_unique<Keeper>(dev_opts());
        auto here = std::make_unique<Keeper>(here_opts());
        const Step step = [&] {
            if (dev) (void)dev->step(1);
            if (here) (void)here->step(1);
        };
        auto w = std::make_unique<Win>(hello(laddr));
        (void)until(step, {w.get()}, [&] { return w->last<thp::Tabs>() != nullptr; }, 3000);
        w->send(ext::Reach{.name = "devd", .argv = stdio_to(raddr)});
        (void)until(step, {w.get()}, [&] { const auto p = w->place("devd"); return p && p->state == S::up; }, 10000);
        w->send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = {"/bin/sh"}, .place = "devd"});
        (void)until(step, {w.get()}, [&] { return has_opened(*w, 1); }, 5000);
        const thp::TabId lt = opened(*w, 1);
        w->send(thp::Attach{.tab = lt, .cols = 80, .rows = 24, .formats = {"vt"}});
        w->send(thp::In{.tab = lt, .data = {"first-life\r"}});
        const bool talks = until(step, {w.get()}, [&] { return w->seen(lt).find("first-life") != std::string::npos; }, 8000);
        const bool rtt = until(step, {w.get()}, [&] { const auto p = w->place("devd"); return p && p->rtt_ms > 0; }, 3000);
        ok(talks && rtt, "keep/places: a place's round trip is known (THP ping), once it is up");

        // dev reboots: its keeper goes, its tab is on its disk
        dev.reset();
        (void)until(step, {w.get()}, [&] { const auto p = w->place("devd"); return p && p->state != S::up; }, 5000);
        dev = std::make_unique<Keeper>(dev_opts());
        const std::size_t before = w->seen(lt).size();
        const bool reborn = until(step, {w.get()}, [&] {
            const auto p = w->place("devd");
            return p && p->state == S::up && w->seen(lt).find("restarted", before) != std::string::npos;
        }, 20000);
        ok(reborn && !w->ended.contains(static_cast<std::uint64_t>(lt)),
           "keep/places: dev rebooted with its tabs on disk: the tab here goes on, its old screen and a note, not an end");
        w->send(thp::In{.tab = lt, .data = {"echo second-\"\"life\r"}});
        const bool second = until(step, {w.get()}, [&] { return w->seen(lt).find("second-life", before) != std::string::npos; }, 15000);
        ok(second, "keep/places: ...and a shell at dev answers in it again");

        // here reboots: its window and keeper go; dev's program never stopped
        w.reset();
        here.reset();
        {
            Win d = hello(raddr, {});
            (void)until(step, {&d}, [&] { return d.last<thp::Tabs>() != nullptr; }, 3000);
            const auto* ts = d.last<thp::Tabs>();
            const thp::TabId rt = ts && !ts->list.empty() ? thp::TabId{ts->list.front().id} : thp::TabId::none;
            d.send(thp::Attach{.tab = rt, .cols = 80, .rows = 24, .formats = {"vt"}});
            d.send(thp::In{.tab = rt, .data = {"echo while-here-was-\"\"down\r"}});
            (void)until(step, {&d}, [&] { return d.seen(rt).find("while-here-was-down") != std::string::npos; }, 8000);
            d.send(thp::Detach{.tab = rt});
            for (int i = 0; i < 20; ++i) step(), d.take();
        }
        here = std::make_unique<Keeper>(here_opts());
        w = std::make_unique<Win>(hello(laddr));
        const bool listed = until(step, {w.get()}, [&] {
            const auto ts = w->tabs_at("devd");
            return ts.size() == 1 && ts.front().id == static_cast<std::uint64_t>(lt);
        }, 5000);
        ok(listed, "keep/places: this machine rebooted: its keeper lists dev's tab again at once, same id");
        w->send(thp::Attach{.tab = lt, .cols = 80, .rows = 24, .formats = {"vt"}});
        const bool resumed = until(step, {w.get()}, [&] {
            const std::string s = w->seen(lt);
            return s.find("second-life") != std::string::npos && s.find("while-here-was-down") != std::string::npos;
        }, 20000);
        ok(resumed, "keep/places: ...reaches dev by itself, and the tab goes on: its screen from disk, then what dev printed meanwhile");
        if (!resumed) {
            const auto p = w->place("devd");
            std::printf("    (devd %d '%s'; seen: %s)\n", p ? static_cast<int>(p->state) : -1, p ? p->detail.c_str() : "",
                        text_of(w->seen(lt)).c_str());
        }
        // a tab closed here while the link is down, and this machine restarts before it is back: it ends at dev all the same
        const Step alone = [&] { (void)here->step(1); };
        if (const pid_t b = bridge_pid(proc_ids(), raddr); resumed && b > 0) {
            (void)::kill(b, SIGKILL);
            (void)until(alone, {w.get()}, [&] { const auto p = w->place("devd"); return p && p->state != S::up; }, 5000);
            w->send(thp::End{.tab = lt});
            const bool closed = until(alone, {w.get()}, [&] { return w->tabs_at("devd").empty(); }, 5000);
            w.reset();
            here.reset();
            here = std::make_unique<Keeper>(here_opts());
            w = std::make_unique<Win>(hello(laddr));
            ok(closed && until(step, {w.get()}, [&] { return dev->tabs() == 0; }, 10000),
               "keep/places: a tab closed here with its link down ends at dev when the link is back, though this machine restarted in between");
        }
        // ...and when it is dev that restarts: with its disk the tab is back under its id, and ends; without, that id is another tab's
        for (const bool disk : {true, false}) {
            const auto at = [&] { const auto p = w->place("devd"); return p && p->state == S::up; };
            (void)until(step, {w.get()}, at, 10000);
            const std::uint32_t req = disk ? 2 : 3;
            w->send(thp::Open{.req = req, .cols = 80, .rows = 24, .argv = cat(), .place = "devd"});
            (void)until(step, {w.get()}, [&] { return has_opened(*w, req) && w->tabs_at("devd").size() == 1; }, 5000);
            const thp::TabId mine = opened(*w, req);
            std::uint64_t there = 0;
            {
                Win d = hello(raddr, {});
                (void)until(step, {&d}, [&] { return d.last<thp::Tabs>() != nullptr; }, 3000);
                if (const auto* ts = d.last<thp::Tabs>(); ts != nullptr && !ts->list.empty()) there = ts->list.front().id;
            }
            dev.reset();
            (void)until(alone, {w.get()}, [&] { return !at(); }, 5000);
            w->send(thp::End{.tab = mine});
            const bool closed = there != 0 && until(alone, {w.get()}, [&] { return w->tabs_at("devd").empty(); }, 5000);
            if (!disk) fs::remove_all(ddisk, ec);
            dev = std::make_unique<Keeper>(dev_opts());
            if (disk) {
                const bool kept = dev->tabs() == 1;
                ok(closed && kept && until(step, {w.get()}, [&] { return at() && dev->tabs() == 0 && w->tabs_at("devd").empty(); }, 15000),
                   "keep/places: a tab closed here while dev restarted ends there, though dev brought it back from its disk");
                continue;
            }
            Win d = hello(raddr, {});
            const Step only_dev = [&] { (void)dev->step(1); };
            std::uint64_t last = 0;
            for (std::uint32_t r = 1; last < there && r <= 64; ++r) {
                d.send(thp::Open{.req = r, .cols = 80, .rows = 24, .argv = cat()});
                if (!until(only_dev, {&d}, [&] { return has_opened(d, r); }, 5000)) break;
                last = static_cast<std::uint64_t>(opened(d, r));
            }
            const std::size_t n = dev->tabs();
            const bool all = closed && last == there && until(step, {w.get(), &d}, [&] { return at() && w->tabs_at("devd").size() == n; }, 15000);
            (void)until(step, {w.get(), &d}, [&] { return dev->tabs() != n; }, 500);
            ok(all && dev->tabs() == n, "keep/places: ...and a new tab there that has the closed one's id is not ended for it");
            if (!all || dev->tabs() != n) std::printf("    (closed %d, id %llu then %llu, %zu tabs of %zu)\n", closed ? 1 : 0, static_cast<unsigned long long>(there), static_cast<unsigned long long>(last), dev->tabs(), n);
            if (const auto* ts = d.last<thp::Tabs>())
                for (const auto& i : ts->list) d.send(thp::End{.tab = thp::TabId{i.id}});
            (void)until(step, {w.get(), &d}, [&] { return dev->tabs() == 0; }, 5000);
        }
        w->send(thp::End{.tab = lt});
        (void)until(step, {w.get()}, [&] { return dev->tabs() == 0; }, 8000);
        w->send(ext::Leave{.name = "devd"});
        for (int i = 0; i < 50; ++i) step();
        w.reset();
        here.reset();
        dev.reset();
        fs::remove_all(ddisk, ec);
        fs::remove_all(hdisk, ec);
    }

    // ── ssh's questions: askpass, through the keeper, to a window ──────────
    {
        const std::string raddr = address("dev2"), laddr = address("here2");
        Keeper dev{Options{.address = raddr, .place = "dev2", .linger_ms = -1}};
        Keeper here{Options{.address = laddr, .linger_ms = -1, .log = laddr + ".log"}};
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
        // the link drops: made again with what let ssh in, nobody asked a second time
        if (const auto pids = proc_ids(); in && !pids.empty()) {
            w.prompts.clear();
            const pid_t b = bridge_pid(pids, raddr);
            if (b > 0) (void)::kill(b, SIGKILL);
            const bool down = b > 0 && until(step, {&w}, [&] {
                const auto p = w.place("dev2");
                return p && p->state != S::up;
            }, 5000);
            const bool back = down && until(step, {&w}, [&] {
                const auto p = w.place("dev2");
                return p && p->state == S::up;
            }, 10000);
            ok(back && w.prompts.empty(), "keep/places: the link drops: it is back by itself, the password given again from the keeper's memory (no window asked)");
            if (!back || !w.prompts.empty()) std::printf("    (down %d, back %d, prompts %zu)\n", down, back, w.prompts.size());
            // a tab there floods beside another: the place's second link is ssh once
            // more, which asks for the password once more -- given from the keeper's
            // memory too, and no window hears of it
            w.prompts.clear();
            w.send(thp::Open{.req = 31, .cols = 80, .rows = 24, .argv = cat(), .place = "dev2"});
            w.send(thp::Open{.req = 32, .cols = 80, .rows = 24, .argv = {self_exe(), "--yes"}, .place = "dev2"});
            const bool two = back && until(step, {&w}, [&] { return has_opened(w, 31) && has_opened(w, 32); }, 8000);
            const thp::TabId tq = two ? opened(w, 31) : thp::TabId::none, tf = two ? opened(w, 32) : thp::TabId::none;
            const auto said = [&](std::string_view what) {
                std::ifstream log{laddr + ".log"};
                for (std::string line; std::getline(log, line);)
                    if (line.find(what) != std::string::npos) return true;
                return false;
            };
            if (two) {
                w.send(thp::Attach{.tab = tq, .cols = 80, .rows = 24, .formats = {"vt"}});
                w.send(thp::Attach{.tab = tf, .cols = 80, .rows = 24, .formats = {"vt"}});
            }
            int turn = 0;
            const bool second = two && until(step, {&w}, [&] { return ++turn % 64 == 0 && (said("it goes by the second link") || said("no second link")); }, 20000) &&
                                said("it goes by the second link");
            ok(second && w.prompts.empty(),
               "keep/places: a tab there floods beside another: the place's second link is let in with the password from the keeper's memory (no window asked)");
            if (!second || !w.prompts.empty()) std::printf("    (two tabs %d, prompts %zu, refused %d)\n", two ? 1 : 0, w.prompts.size(), said("no second link") ? 1 : 0);
            if (two) {
                w.send(thp::End{.tab = tf});
                w.send(thp::End{.tab = tq});
                (void)until(step, {&w}, [&] { return w.ended.contains(static_cast<std::uint64_t>(tf)) && w.ended.contains(static_cast<std::uint64_t>(tq)); }, 5000);
            }
        }
        w.send(ext::Leave{.name = "dev2"});
        (void)until(step, {&w}, [&] { return !w.place("dev2"); }, 3000);
        // left: nothing of it is remembered. Reached again, ssh's question comes to the window
        w.prompts.clear();
        w.send(ext::Reach{.name = "dev2", .argv = fake});
        const bool q3 = until(step, {&w}, asked, 8000);
        ok(q3, "keep/places: ...a place that was left is asked for again: its password went with it");
        if (q3) w.send(ext::Answer{.id = std::ranges::find_if(w.prompts, [](const ext::Prompt& p) { return p.done == 0; })->id, .cancel = 1});
        (void)until(step, {&w}, [&] {
            const auto p = w.place("dev2");
            return p && p->state == S::failed;
        }, 5000);
        w.prompts.clear();
        w.send(ext::Leave{.name = "dev2"});
        (void)until(step, {&w}, [&] { return !w.place("dev2"); }, 3000);

        // ...the window's way (kept::reach, watch_places, answer): the reach
        // waits as long as the question is open, past its own timeout
        mayag::scope([&](mayag::Nursery& n) {
            // what the three helpers say: each fact written before its flag
            // is raised, read after it is seen up
            struct Said {
                mayag::Flag reached, reach_ok, heard, went, answered, enough;
                mayag::Cell<kept::Question> question;
                mayag::Cell<std::string> why;
            };
            const auto said = mayag::CoOwned<Said>::make();
            auto reacher = n.spawn([](std::vector<std::string> argv, std::string at, mayag::CoOwned<Said> s) {
                std::string why;
                if (kept::reach("dev2", argv, kept::Want{.address = at}, &why, 1200)) s->reach_ok.raise();
                else s->why.with([](std::string& mine, std::string got) { mine = std::move(got); }, std::move(why));
                s->reached.raise();
            }, fake, laddr, said);
            auto watcher = n.spawn([](std::string at, mayag::CoOwned<Said> s) {
                kept::watch_places(at, [&] { return s->enough.up(); }, [](const std::vector<kept::PlaceNow>&) {},
                                   [&](kept::Question q) {
                                       if (q.done) s->went.raise();
                                       else if (q.place == "dev2" && !s->heard.up()) {
                                           s->question.with([](kept::Question& mine, kept::Question got) { mine = std::move(got); }, std::move(q));
                                           s->heard.raise();
                                       }
                                   });
            }, laddr, said);
            const bool shown = until(step, {&w}, [&] { return said->heard.up(); }, 8000);
            const kept::Question q = said->question.read([](const kept::Question& mine) { return mine; });
            // hold it past the reach's 1.2 s: it must still be waiting
            const auto hold = Clock::now() + std::chrono::milliseconds(1800);
            (void)until(step, {&w}, [&] { return Clock::now() >= hold; }, 3000);
            const bool waited = !said->reached.up();
            auto answerer = n.spawn([](kept::Question asked, mayag::CoOwned<Said> s) {
                if (kept::answer(asked.address, asked.id, "sesame", false)) s->answered.raise();
            }, q, said);
            const bool let_in = until(step, {&w}, [&] { return said->reach_ok.up() && said->went.up(); }, 8000);
            answerer.join();
            said->enough.raise();
            for (int i = 0; i < 20 && !said->reached.up(); ++i) step();
            if (!said->reached.up()) (void)until(step, {&w}, [&] { return said->reached.up(); }, 5000);
            watcher.join();
            reacher.join();
            ok(shown && q.kind == kept::Question::Kind::secret && q.text.find("password") != std::string::npos,
               "keep/places: a window's watch hears ssh's question (x-hand-prompt), with its kind and words");
            ok(waited && said->answered.up() && let_in, "keep/places: ...the window's reach waits while it is open, and its answer lets the place in");
            if (!(waited && said->answered.up() && let_in))
                std::printf("    (shown %d, waited %d, answered %d, reach ok %d, the question went %d, reached %d)\n", shown ? 1 : 0, waited ? 1 : 0, said->answered.up() ? 1 : 0,
                            said->reach_ok.up() ? 1 : 0, said->went.up() ? 1 : 0, said->reached.up() ? 1 : 0);
            if (!(waited && said->answered.up() && let_in)) {
                std::printf("    (the reach says: %s; question %u at %s)\n", said->why.read([](const std::string& mine) { return mine; }).c_str(), q.id, q.address.c_str());
                std::ifstream in{laddr + ".log"};
                std::vector<std::string> lines;
                for (std::string line; std::getline(in, line);)
                    if (line.find("dev2") != std::string::npos || line.find("link ") != std::string::npos) lines.push_back(line.substr(0, 240));
                for (std::size_t i = lines.size() > 30 ? lines.size() - 30 : 0; i < lines.size(); ++i) std::printf("      %s\n", lines[i].c_str());
            }
            w.send(ext::Leave{.name = "dev2"});
            (void)until(step, {&w}, [&] { return !w.place("dev2"); }, 3000);
        });
        // ...and an answer counts though the helper that gave it left before this
        // keeper said hello back (it waits a second for that: a keeper busier than
        // that read the hello, found the socket closed, and let the answer go --
        // ssh went on waiting for a password that had been typed)
        {
            w.prompts.clear();
            w.send(ext::Reach{.name = "dev2", .argv = fake});
            const bool q4 = until(step, {&w}, asked, 8000);
            if (q4) {
                ipc::Conn c = ipc::Conn::connect(laddr);
                std::string out = thp::encode(thp::Hello{.who = "hand answer", .caps = {std::string{ext::kCap}}});
                out += thp::encode(ext::Answer{.id = std::ranges::find_if(w.prompts, [](const ext::Prompt& p) { return p.done == 0; })->id, .text = "sesame"});
                (void)c.send_all(out, 1000);
            }   // (and gone, before the keeper's next turn)
            const bool in4 = q4 && until(step, {&w}, [&] {
                const auto p = w.place("dev2");
                return p && p->state == S::up;
            }, 8000);
            ok(in4, "keep/places: ...and an answer counts though the helper that gave it has left before the keeper's hello back");
            w.prompts.clear();
            w.send(ext::Leave{.name = "dev2"});
            (void)until(step, {&w}, [&] { return !w.place("dev2"); }, 3000);
        }
        // ...and a keeper that has no places to tell (an older one; Windows, where nothing
        // relays) still tells the watch its tabs: the tabs page's only word of what runs
        // in the background there
        mayag::scope([&](mayag::Nursery& n) {
            struct Said {
                mayag::Flag told, enough;
            };
            const auto said = mayag::CoOwned<Said>::make();
            const std::string plain = address("plain");
            ipc::Listener door = ipc::Listener::listen(plain);
            auto watcher = n.spawn([](std::string at, mayag::CoOwned<Said> s) {
                kept::watch_places(at, [&] { return s->enough.up(); }, [](const std::vector<kept::PlaceNow>&) {}, {},
                                   [&](const std::string&, std::vector<kept::Row> rows) {
                                       if (rows.size() == 1 && rows.front().id == 7) s->told.raise();
                                   });
            }, plain, said);
            std::optional<ipc::Conn> in;
            const bool told = until(step, {&w}, [&] {
                if (!in && (in = door.accept())) {
                    std::string out = thp::encode(thp::Hello{.who = "a keeper with no places", .caps = {"instance=plain"}});
                    out += thp::encode(thp::Tabs{.list = {thp::TabInfo{.id = 7, .title = "kept"}}});
                    (void)in->send_all(out, 1000);
                }
                return said->told.up();
            }, 5000);
            said->enough.raise();
            watcher.join();
            ok(told, "keep/places: a keeper with no places to tell (no relay there) still tells a window's watch its tabs");
        });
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
        // ...and it can still be ended from here (0.6.0: a keeper that had been replaced in place ignored it)
        const bool asked = up && kept::end_tab(laddr, static_cast<std::uint64_t>(l1));
        const bool ended = until(step, {&w, &d}, [&] {
            const auto* ts = d.last<thp::Tabs>();
            return ts != nullptr && std::ranges::none_of(ts->list, [](const thp::TabInfo& i) { return i.state != thp::TabInfo::State::ended; });
        }, 5000);
        ok(asked && ended, "keep/places: ...and the tab can still be ended from here, at dev");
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
                const bool alive = pty_read(p.fd(), got, 50);   // the last bytes come with the EOF
                p.tee(got);
                bytes += got.size();
                tail += got;
                if (tail.size() > 64) tail.erase(0, tail.size() - 64);
                all = tail.find(last) != std::string::npos;
                if (!alive) break;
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

    // ── a screen in parts, and the screen alone for a skip ahead (ext part) ──────────
    // What another machine's keeper asks of this one: its every tab comes
    // through one link, and a screen with its history in one frame is megabytes
    // in front of them all.
    {
        const std::string paddr = address("parts");
        Keeper pk{Options{.address = paddr, .ring = 64u << 10, .linger_ms = -1}};
        const Step pstep = [&] { (void)pk.step(1); };
        Win pw = hello(paddr, {std::string{ext::kPartsCap}, std::string{ext::kLentCap}, "window=65536"});
        // the next snapshot of `tab` after got[from], and the parts before it
        struct Screen { std::vector<ext::Part> parts; const thp::Snapshot* snap = nullptr; std::string data; };
        const auto screen_after = [&](std::size_t from, thp::TabId tab) {
            Screen s;
            (void)until(pstep, {&pw}, [&] {
                for (std::size_t i = from; i < pw.got.size(); ++i)
                    if (const auto* x = std::get_if<thp::Snapshot>(&pw.got[i]); x != nullptr && x->tab == tab) return true;
                return false;
            }, 10000);
            for (std::size_t i = from; i < pw.got.size() && s.snap == nullptr; ++i) {
                if (const auto* p = std::get_if<ext::Part>(&pw.got[i]); p != nullptr && p->tab == static_cast<std::uint64_t>(tab)) s.parts.push_back(*p);
                if (const auto* x = std::get_if<thp::Snapshot>(&pw.got[i]); x != nullptr && x->tab == tab) s.snap = x;
            }
            for (const ext::Part& p : s.parts) s.data += p.data.data;
            if (s.snap != nullptr) s.data += s.snap->data.data;
            return s;
        };
        const auto model_of = [](const std::string& vt) {
            toe::term::Model m{toe::term::Config{}, toe::Extent{200, 50}};
            (void)toe::term::feed_output(m, vt);
            return m;
        };
        {   // a program that prints without end, and a link it has run past
            pw.send(thp::Open{.req = 1, .cols = 200, .rows = 50, .argv = {self_exe(), "--lines", "400000000", "150"}});
            (void)until(pstep, {&pw}, [&] { return has_opened(pw, 1); }, 5000);
            const thp::TabId ft = opened(pw, 1);
            pw.send(thp::Attach{.tab = ft, .cols = 200, .rows = 50, .have = 0, .formats = {"vt"}});   // ...and no ack
            (void)until(pstep, {&pw}, [&] { return pw.seen(ft).size() >= 65536; }, 5000);
            (void)until(pstep, {&pw}, [] { return false; }, 300);   // thousands of lines on, and ten thousand above the screen
            const std::size_t g0 = pw.got.size();
            pw.send(thp::Ack{.tab = ft, .upto = pw.seen(ft).size()});
            const Screen thin = screen_after(g0, ft);
            const bool is_thin = thin.snap != nullptr && thin.parts.size() == 1 && thin.parts[0].first == 1 && thin.parts[0].thin == 1;
            const toe::term::Model tm = model_of(thin.data);
            ok(is_thin && thin.data.size() < 32000 && tm.screen.history_rows() == 0 && text_of(tm).find("line ") != std::string::npos,
               "keep/parts: a link run past by a flood is skipped ahead with the screen alone (said so by a part): a few KB, whatever the history");
            if (thin.snap != nullptr) std::printf("    (the screen alone: %zu bytes, %zu part(s), %d rows above it)\n", thin.data.size(), thin.parts.size(), tm.screen.history_rows());
            pw.send(thp::End{.tab = ft});
            (void)until(pstep, {&pw}, [&] { return pk.tabs() == 0; }, 5000);
        }
        // a program that has stopped, and a link far behind it: where it stands, whole, in parts
        constexpr int kN = 60000;
        const std::uint64_t total = std::uint64_t{kN} * 161;   // (a colour, 150 columns, the colour off, CR LF -- at least)
        pw.send(thp::Open{.req = 2, .cols = 200, .rows = 50, .argv = {self_exe(), "--lines", std::to_string(kN), "150"}});
        (void)until(pstep, {&pw}, [&] { return has_opened(pw, 2); }, 5000);
        const thp::TabId pt = opened(pw, 2);
        const auto id = static_cast<std::uint64_t>(pt);
        pw.send(thp::Attach{.tab = pt, .cols = 200, .rows = 50, .have = 0, .formats = {"vt"}});   // ...and no ack: the program runs past it
        // (a listing comes when something changes, not as a tab prints: the one this
        // window has is from when the program was named, megabytes back on a build
        // that prints for longer than a second -- the thread sanitizer's. So ask: a
        // hello is answered with one)
        const auto stands = [&] {
            Win ask = hello(paddr, {});
            (void)until(pstep, {&pw, &ask}, [&] { return ask.last<thp::Tabs>() != nullptr; }, 2000);
            std::uint64_t at = 0;
            if (const auto* ts = ask.last<thp::Tabs>())
                for (const thp::TabInfo& i : ts->list)
                    if (i.id == id) at = i.at;
            ask.send(thp::Bye{});
            (void)ask.conn.flush();
            return at;
        };
        std::uint64_t at_now = 0;
        auto moved = Clock::now();
        auto asked = moved;
        const bool printed = until(pstep, {&pw}, [&] {   // all of it, and its offset still
            if (Clock::now() - asked < std::chrono::milliseconds(250)) return false;
            if (const std::uint64_t at = stands(); at != at_now) {
                at_now = at;
                moved = Clock::now();
            }
            asked = Clock::now();
            return at_now >= total && asked - moved > std::chrono::milliseconds(1500);
        }, 60000);
        const std::size_t g1 = pw.got.size();
        pw.send(thp::Ack{.tab = pt, .upto = pw.seen(pt).size()});
        const Screen whole = screen_after(g1, pt);
        // (where it stands: the offset the last listing said -- nothing printed since)
        bool in_parts = printed && whole.snap != nullptr && whole.parts.size() >= 2 && whole.snap->data.data.size() <= 65536 && whole.snap->at == at_now;
        for (std::size_t i = 0; i < whole.parts.size(); ++i)
            in_parts = in_parts && whole.parts[i].first == (i == 0 ? 1 : 0) && whole.parts[i].thin == 0 && whole.parts[i].data.data.size() <= 65536;
        const toe::term::Model wm = model_of(whole.data);
        const std::string wt = text_of(wm);
        bool every = wm.screen.history_rows() >= 9000;
        std::string odd;
        {   // each row the line after the one above it, down to the last
            std::size_t at = 0;
            const int first = kN - (wm.screen.history_rows() + 49) + 1;   // (the cursor's row is empty, below the last line)
            for (int n = first; n <= kN && every; ++n) {
                const std::string want = "line " + std::to_string(n) + " =";
                every = wt.compare(at, want.size(), want) == 0;
                if (!every) odd = "wanted \"" + want + "\", row says \"" + wt.substr(at, 24) + "\"";
                at = wt.find('\n', at);
                at = at == std::string::npos ? wt.size() : at + 1;
            }
        }
        ok(in_parts && every, "keep/parts: a link far behind a program that has stopped is sent where it stands, whole, in parts of a frame each: every line of the history, none missing, nothing to follow");
        if (whole.snap != nullptr)
            std::printf("    (the whole: %zu bytes in %zu parts and the snapshot; %d rows of history%s%s)\n", whole.data.size(), whole.parts.size(), wm.screen.history_rows(),
                        odd.empty() ? "" : "; ", odd.c_str());
        if (!in_parts && whole.snap != nullptr) {
            std::printf("    (printed %d: the listing said %llu of at least %llu; the snapshot is at %llu, %zu bytes; parts:", printed ? 1 : 0,
                        static_cast<unsigned long long>(at_now), static_cast<unsigned long long>(total), static_cast<unsigned long long>(whole.snap->at),
                        whole.snap->data.data.size());
            for (const ext::Part& p : whole.parts) std::printf(" %d/%d/%zu", static_cast<int>(p.first), static_cast<int>(p.thin), p.data.data.size());
            std::printf(")\n");
        }
        pw.send(thp::End{.tab = pt});
        (void)until(pstep, {&pw}, [&] { return pk.tabs() == 0; }, 5000);

        // a phone: the screen first, and its history behind it while the tab goes on
        if (std::filesystem::exists("/bin/sh")) {
            Win ph = hello(paddr, {std::string{ext::kPartsCap}, std::string{ext::kBehindCap}, "window=1048576"});
            ph.send(thp::Open{.req = 3, .cols = 200, .rows = 50, .argv = {"/bin/sh", "-c", "i=0; while [ $i -lt 6000 ]; do i=$((i+1)); printf '\\033[3%dmline %d\\033[0m of a long tab, in many colours and words\\n' $((i%8)) $i; done; exec cat"}});
            (void)until(pstep, {&ph}, [&] { return has_opened(ph, 3); }, 5000);
            const thp::TabId bt = opened(ph, 3);
            const auto bid = static_cast<std::uint64_t>(bt);
            // (printed to nobody, all of it: its offset stands still)
            for (std::uint64_t was = 1, now = 0; now == 0 || now != was;) {
                was = now;
                (void)until(pstep, {&ph}, [] { return false; }, 400);
                Win ask = hello(paddr, {});
                (void)until(pstep, {&ph, &ask}, [&] { return ask.last<thp::Tabs>() != nullptr; }, 2000);
                if (const auto* ts = ask.last<thp::Tabs>())
                    for (const thp::TabInfo& i : ts->list) if (i.id == bid) now = i.at;
                ask.send(thp::Bye{});
                (void)ask.conn.flush();
            }
            const std::size_t g = ph.got.size();
            ph.send(thp::Attach{.tab = bt, .cols = 200, .rows = 50, .formats = {"x-toe-pack-1"}});
            // read as a phone does: what comes while the history does goes to the screen, and on top of it
            toe::term::Model near{toe::term::Config{}, toe::Extent{200, 50}}, full{toe::term::Config{}, toe::Extent{200, 50}};
            std::size_t next = g, first_size = 0, out_between = 0;
            std::uint64_t at = 0, full_at = 0;
            int first_rows = -1;
            bool under = false, typed = false;
            std::string parts, since;
            const auto read_on = [&] {
                for (; next < ph.got.size(); ++next) {
                    if (const auto* p = std::get_if<ext::Part>(&ph.got[next]); p != nullptr && p->tab == bid) {
                        if (p->first != 0) { parts.clear(); since.clear(); under = p->thin == 2; }
                        parts += p->data.data;
                    } else if (const auto* x = std::get_if<thp::Snapshot>(&ph.got[next]); x != nullptr && x->tab == bt) {
                        const std::string data = parts + x->data.data;
                        parts.clear();
                        if (!under) {
                            (void)toe::term::unpack(near, data);
                            first_size = data.size();
                            first_rows = near.screen.history_rows();
                            at = x->at;
                        } else {
                            (void)toe::term::unpack(full, data);
                            (void)toe::term::feed_output(full, since);
                            full_at = x->at + since.size();
                            out_between = since.size();
                        }
                    } else if (const auto* o = std::get_if<thp::Out>(&ph.got[next]); o != nullptr && o->tab == bt) {
                        (void)toe::term::feed_output(near, o->data.data);
                        at += o->data.data.size();
                        if (under && full_at == 0) since += o->data.data;
                        if (full_at != 0) { (void)toe::term::feed_output(full, o->data.data); full_at += o->data.data.size(); }
                    }
                }
            };
            const bool all = until(pstep, {&ph}, [&] {
                read_on();
                if (first_rows >= 0 && !std::exchange(typed, true)) ph.send(thp::In{.tab = bt, .data = {"typed meanwhile\n"}});
                return full_at != 0 && text_of(full).find("typed meanwhile\ntyped meanwhile") != std::string::npos;
            }, 10000);
            ok(first_rows >= 0 && first_rows <= 200 && first_size < 64u << 10 && all && full_at == at && full.screen.history_rows() > 5900 && text_of(full).find("line 1 of") != std::string::npos &&
                   text_of(full).ends_with(text_of(near).substr(text_of(near).find("line "))),
               "keep/parts: a phone is sent a tab's screen first, then all of its history under it, and the tab goes on meanwhile");
            std::printf("    (first: %zu bytes, %d rows above it; all: %d rows; %zu bytes of output in between; at %llu, and with its history %llu)\n", first_size, first_rows, full.screen.history_rows(), out_between,
                        static_cast<unsigned long long>(at), static_cast<unsigned long long>(full_at));
            // ...and to one from before that, the whole in the screen's place
            Win was = hello(paddr, {std::string{ext::kPartsCap}, "window=1048576"});
            was.send(thp::Attach{.tab = bt, .cols = 200, .rows = 50, .formats = {"x-toe-pack-1"}});
            std::vector<std::pair<std::size_t, int>> screens;   // its size, and whether it was said to be the screen alone
            std::size_t read_to = 0, size = 0;
            int alone = 0;
            (void)until(pstep, {&was}, [&] {
                for (; read_to < was.got.size(); ++read_to) {
                    if (const auto* p = std::get_if<ext::Part>(&was.got[read_to])) {
                        if (p->first != 0) { size = 0; alone = p->thin; }
                        size += p->data.data.size();
                    } else if (const auto* x = std::get_if<thp::Snapshot>(&was.got[read_to])) {
                        screens.emplace_back(size + x->data.data.size(), alone);
                        size = 0;
                        alone = 0;
                        was.send(thp::Ack{.tab = bt, .upto = x->at});
                    }
                }
                return screens.size() == 2;
            }, 5000);
            ok(screens.size() == 2 && screens[0].second == 1 && screens[0].first < 64u << 10 && screens[1].second == 0 && screens[1].first > 128u << 10,
               "keep/parts: an older phone is sent the screen first too, and the whole in its place");
            // ...when it is due, by a keeper that nothing else wakes (stepped with no end to
            // its waits, as its own process is; forty more tabs, for a turn of its loop to
            // take a moment): left lying, it came with the next probe
            {
                const std::string oaddr = address("itself");
                std::vector<double> took;
                mayag::scope([&](mayag::Nursery& n) {
                    const auto done = mayag::CoOwned<mayag::Flag>::make();
                    auto by_itself = n.spawn([](std::string at, mayag::CoOwned<mayag::Flag> enough) {
                        keep::Keeper own{keep::Options{.address = at, .linger_ms = -1}};
                        while (own.ok() && !enough->up()) (void)own.step(-1);
                    }, oaddr, done);
                    for (int i = 0; i < 250 && !ipc::Conn::connect(oaddr).ok(); ++i) mayag::pause_for(std::chrono::milliseconds(10));
                    Win lone = hello(oaddr, {std::string{ext::kPartsCap}, std::string{ext::kBehindCap}, "window=1048576"});
                    const Step only = [&] {
                        (void)lone.conn.flush();
                        std::string b;
                        if (lone.conn.read_wait(b, 5) > 0) lone.in.feed(b);
                    };
                    lone.send(thp::Open{.req = 1, .cols = 200, .rows = 50, .argv = {"/bin/sh", "-c", "i=0; while [ $i -lt 6000 ]; do i=$((i+1)); echo \"line $i of a long tab\"; done; exec cat"}});
                    for (std::uint32_t i = 2; i <= 41; ++i) lone.send(thp::Open{.req = i, .cols = 80, .rows = 24, .argv = cat()});
                    (void)until(only, {&lone}, [&] { return has_opened(lone, 1) && has_opened(lone, 41); }, 5000);
                    const thp::TabId lt = opened(lone, 1);
                    for (int i = 0; i < 13; ++i) {
                        const auto began = std::chrono::steady_clock::now();
                        std::size_t seen = lone.got.size();
                        lone.send(thp::Attach{.tab = lt, .cols = 200, .rows = 50, .formats = {"x-toe-pack-1"}});
                        int whole = 0;
                        (void)until(only, {&lone}, [&] {
                            for (; seen < lone.got.size(); ++seen)
                                if (const auto* x = std::get_if<thp::Snapshot>(&lone.got[seen])) { ++whole; lone.send(thp::Ack{.tab = lt, .upto = x->at}); }
                            return whole == 2;
                        }, 3000);
                        // (the first while it still prints: not counted)
                        if (i > 0) took.push_back(whole == 2 ? std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() : 3000.0);
                        lone.send(thp::Detach{.tab = lt});
                        (void)lone.conn.flush();
                    }
                    done->raise();
                    lone.send(thp::Ping{.id = 1});
                    (void)lone.conn.flush();
                    (void)by_itself.join();
                });
                std::ranges::sort(took);
                ok(took.back() < 600.0, "keep/parts: ...and its history as soon as it is due, though nothing else wakes the keeper");
                std::printf("    (twelve times: %.0f ms at best, %.0f in the middle, %.0f at worst)\n", took.front(), took[took.size() / 2], took.back());
            }
            ph.send(thp::End{.tab = bt});
            (void)until(pstep, {&ph, &pw}, [&] { return pk.tabs() == 0; }, 5000);
        }
    }

    // ── a slow link: a key in one tab there, beside another tab's flood ────────────
    // Every tab of a place shares one stream. What is in it of the flood when a
    // key's echo is written there is in front of the echo, and on a slow link
    // that is time: the keepers must keep little of it in flight.
    {
        const std::string raddr = address("slowdev"), laddr = address("slowhere");
        // HAND_CHECK_FAR / HAND_CHECK_HERE: another hand's binary as the keeper there / here
        // (an older release at one end of the link, this one at the other)
        // (`one`: with one link to a place whatever its tabs print -- what these
        // checks are of; the second link has its own, below)
        const auto keeper = [](const char* env, const std::string& addr, bool one) {
            const char* exe = std::getenv(env);
            const bool other = exe != nullptr && *exe != '\0';
            if (!other && !one) return keep::ensure(addr);
            if (other) std::printf("    (%s: %s)\n", env, exe);
            std::vector<std::string> argv{other ? std::string{exe} : self_exe(), "keep", "--address", addr};
            if (!other) argv.emplace_back("--one-link");
            spawn_detached(argv);
            for (int i = 0; i < 100; ++i) {
                mayag::pause_for(std::chrono::milliseconds(20));
                if (ipc::Conn::connect(addr).ok()) return true;
            }
            return false;
        };
        const bool mixed = std::getenv("HAND_CHECK_FAR") != nullptr || std::getenv("HAND_CHECK_HERE") != nullptr;
        // (HAND_CHECK_VIA, below: the keeper here as a user's is, with its second link, unless HAND_CHECK_ONE_LINK)
        const bool one_link = std::getenv("HAND_CHECK_VIA") == nullptr || *std::getenv("HAND_CHECK_VIA") == '\0' || std::getenv("HAND_CHECK_ONE_LINK") != nullptr;
        const bool both = keeper("HAND_CHECK_FAR", raddr, false) && keeper("HAND_CHECK_HERE", laddr, one_link);
        Win w = hello(laddr);
        const Step none = [&] {
            (void)w.conn.flush();
            std::string b;
            if (w.conn.read_wait(b, 5) > 0) w.in.feed(b);
        };
        struct Link { const char* name; const char* says; long rate, held; int width; std::uint16_t cols, rows; double med, worst, still; int delay = 0; double least = 0.0; int every = 0; };
        // Every tab the far keeper has, ended there. A tab's end goes by its own link
        // and a place's leaving by the window's: an end that comes after its place has
        // gone ends nothing, and the tab runs on there -- by the last of these checks
        // five floods did, each with a processor to itself and the far keeper reading
        // all of them, beside whatever was being timed.
        const auto end_there = [&] {
            Win far = hello(raddr, {});
            const Step turn = [&] {
                none();
                (void)far.conn.flush();
                std::string b;
                if (far.conn.read_wait(b, 5) > 0) far.in.feed(b);
            };
            (void)until(turn, {&w, &far}, [&] { return far.last<thp::Tabs>() != nullptr; }, 2000);
            if (const auto* ts = far.last<thp::Tabs>())
                for (const thp::TabInfo& i : ts->list)
                    if (i.state != thp::TabInfo::State::ended) far.send(thp::End{.tab = thp::TabId{i.id}});
            (void)until(turn, {&w, &far}, [&] {
                const auto st = keep::status(raddr);
                return st && std::ranges::none_of(st->tabs, [](const auto& t) { return t.state != 2; });
            }, 5000);
            far.send(thp::Bye{});
            (void)far.conn.flush();
        };
        // HAND_CHECK_VIA="ssh -T host": that command is the link, with `<this hand> keep
        // --stdio --address <the far keeper's>` after it -- a real ssh, over whatever is
        // between (tools/bench/wan.sh: a link that loses packets). Figures, and the one
        // claim that keys echo; the rest of this suite is not run then.
        const char* via = std::getenv("HAND_CHECK_VIA");
        if (via != nullptr && *via == '\0') via = nullptr;
        const auto beside = [&](const Link& k, const char* claim, const char* claim_flood) {
        std::vector<std::string> link{self_exe(), "--slow-link", std::to_string(k.rate), std::to_string(k.held), raddr, std::to_string(k.delay)};
        if (via != nullptr) {
            link.clear();
            for (std::string_view rest{via}; !rest.empty();) {
                const std::size_t sp = std::min(rest.find(' '), rest.size());
                if (sp > 0) link.emplace_back(rest.substr(0, sp));
                rest.remove_prefix(std::min(sp + 1, rest.size()));
            }
            link.insert(link.end(), {self_exe(), "keep", "--stdio", "--address", raddr});
        }
        w.send(ext::Reach{.name = k.name, .argv = std::move(link)});
        const bool up = until(none, {&w}, [&] {
            const auto p = w.place(k.name);
            return p && p->state == S::up;
        }, 10000);
        std::string why;
        std::optional<kept::Taken> f, c;
        if (both && up) {
            std::vector<std::string> args{"--lines", "400000000"};
            if (k.width != 0 || k.every != 0) args.push_back(std::to_string(k.width));
            if (k.every != 0) args.push_back(std::to_string(k.every));
            f = kept::open(PtySpec{.cols = k.cols, .rows = k.rows, .shell = self_exe(), .args = args}, kept::Want{.address = laddr, .place = k.name}, &why);
            c = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = laddr, .place = k.name}, &why);
        }
        if (f && c) {
            Pty fp{f->pty}, cp{c->pty};
            (void)fp.prelude();
            (void)cp.prelude();
            std::size_t flooded = 0;
            auto flood_seen = Clock::now();
            double still = 0.0;   // the longest the flooding tab itself brought nothing
            const auto drain = [&] {   // the window's reader of the flooding tab
                for (std::size_t took = 0; took < (256u << 10);) {
                    std::string got;
                    if (!pty_read(fp.fd(), got, 0) || got.empty()) break;
                    fp.tee(got);
                    took += got.size();
                    flooded += got.size();
                    flood_seen = Clock::now();
                }
                still = std::max(still, std::chrono::duration<double, std::milli>(Clock::now() - flood_seen).count());
            };
            const auto run_for = [&](int ms) {
                for (const auto end = Clock::now() + std::chrono::milliseconds(ms); Clock::now() < end;) {
                    drain();
                    std::string got;
                    (void)pty_read(cp.fd(), got, 2);
                    cp.tee(got);
                }
            };
            run_for(2500);   // the flood under way, the link full
            // What the tabs there have printed, all told: the far keeper's own listing.
            // (A program that prints so much every ms prints less on a machine with no
            // processor to spare, and the link can bring no more than was printed.)
            const auto printed_there = [&]() -> std::uint64_t {
                if (k.every == 0) return 0;
                Win ask = hello(raddr, {});
                (void)until(none, {&w, &ask}, [&] { return ask.last<thp::Tabs>() != nullptr; }, 2000);
                std::uint64_t at = 0;
                if (const auto* ts = ask.last<thp::Tabs>())
                    for (const thp::TabInfo& i : ts->list) at += i.at;
                ask.send(thp::Bye{});
                (void)ask.conn.flush();
                return at;
            };
            const std::uint64_t p0 = printed_there();
            const std::size_t f0 = flooded;
            still = 0.0;
            flood_seen = Clock::now();
            const auto t0 = Clock::now();
            std::vector<double> lat;
            for (int i = 0; i < 12; ++i) {
                const std::string mark = "k" + std::to_string(100 + i) + "!";
                std::string echo;
                const auto kt = Clock::now();
                cp.write(mark);
                while (echo.find(mark) == std::string::npos && Clock::now() - kt < std::chrono::seconds(8)) {
                    drain();
                    std::string got;
                    (void)pty_read(cp.fd(), got, 2);
                    cp.tee(got);
                    echo += got;
                }
                if (echo.find(mark) != std::string::npos) lat.push_back(std::chrono::duration<double, std::milli>(Clock::now() - kt).count());
                // (not in step with the flood: on a far link it comes a skip ahead at a
                // time, a round trip apart, and a key typed a fixed while after the last
                // echo fell at the same moment of that every time)
                run_for(40 + (i * 37) % 61);
            }
            run_for(1500);
            const double secs = std::chrono::duration<double>(Clock::now() - t0).count();
            const std::uint64_t printed = printed_there() - p0;
            std::ranges::sort(lat);
            const double med = lat.empty() ? 1e9 : lat[lat.size() / 2], worst = lat.empty() ? 1e9 : lat.back();
            std::printf("    (%s, the flood arriving at %.2f MB/s and never still for longer than %.0f ms: a key's echo in another tab median %.0f ms, worst %.0f ms, %zu of 12)\n",
                        k.says, static_cast<double>(flooded - f0) / 1e6 / std::max(secs, 1e-3), still, med, worst, lat.size());
            if (printed != 0) std::printf("    (the program there printed %.2f MB/s meanwhile)\n", static_cast<double>(printed) / 1e6 / std::max(secs, 1e-3));
            ok(lat.size() == 12 && med < k.med && worst < k.worst, claim);
            ok(flooded > f0 && still < k.still &&
               (static_cast<double>(flooded - f0) / std::max(secs, 1e-3) >= k.least * static_cast<double>(k.rate) ||
                (printed != 0 && static_cast<double>(flooded - f0) >= 0.8 * static_cast<double>(printed))),
               claim_flood);
            fp.end();
            cp.end();
        } else {
            ok(false, claim);
            std::printf("    (both %d, up %d: %s)\n", both ? 1 : 0, up ? 1 : 0, why.c_str());
        }
        w.send(ext::Leave{.name = k.name});
        (void)until(none, {&w}, [&] { return !w.place(k.name).has_value(); }, 3000);
        end_there();
        };
        if (via != nullptr) {
            const int rounds = std::getenv("HAND_CHECK_ROUNDS") != nullptr ? std::clamp(std::atoi(std::getenv("HAND_CHECK_ROUNDS")), 1, 100) : 1;
            for (int round = 0; round < rounds; ++round) {
                beside(Link{.name = "via", .says = "by HAND_CHECK_VIA, beside a flood of short lines", .rate = 0, .held = 0, .width = 0, .cols = 80, .rows = 24,
                            .med = 8000.0, .worst = 8000.0, .still = 1e9},
                       "keep/places: by the given link, a key in one tab there has its echo beside another tab's flood", "keep/places: ...which arrives");
                beside(Link{.name = "via", .says = "by HAND_CHECK_VIA, beside lines 180 wide in colour", .rate = 0, .held = 0, .width = 180, .cols = 200, .rows = 50,
                            .med = 8000.0, .worst = 8000.0, .still = 1e9},
                       "keep/places: ...and beside a flood of wide lines", "keep/places: ...which arrives");
                beside(Link{.name = "via", .says = "by HAND_CHECK_VIA, beside 4 KB printed every ms", .rate = 0, .held = 0, .width = 0, .cols = 80, .rows = 24,
                            .med = 8000.0, .worst = 8000.0, .still = 1e9, .every = 1},
                       "keep/places: ...and beside a program that prints steadily", "keep/places: ...which arrives");
            }
            return;
        }
        // 1 MB/s, and a megabyte of it taken ahead (a send buffer, ssh's window): what
        // the far keeper has on its way is what the link carries in a moment (kAhead),
        // whatever it carries -- a window of 128 KiB was a quarter of a second of this
        // link, and two and a half of the next
        beside(Link{.name = "slow", .says = "a link of 1 MB/s with a megabyte held in it", .rate = 1000000, .held = 1000000, .width = 0, .cols = 80, .rows = 24,
                    .med = 120.0, .worst = 400.0, .still = 1500.0, .least = 0.5},
               "keep/places: on a slow link, a key in one tab there is not held behind another tab's flood",
               "keep/places: ...and the flood itself keeps arriving, at most of what the link carries");
        beside(Link{.name = "phone", .says = "a link of 100 KB/s with a megabyte held in it", .rate = 100000, .held = 1000000, .width = 0, .cols = 80, .rows = 24,
                    .med = 350.0, .worst = 900.0, .still = 2500.0, .least = 0.4},
               "keep/places: ...nor on one of 100 KB/s",
               "keep/places: ...which the flood still fills");
        // ...nor behind a program that prints a little at a time, all the time: 4 KB
        // every 10 ms, four times what the link carries. A tab with little to say in
        // a turn goes ahead of a full link (a key's echo), and such a program has
        // little to say in every turn: all of it went ahead until the tab's window
        // was full -- and with the window a keeper that measures is given (0.6.7),
        // that is the megabyte the link takes ahead: two of the twelve keys here
        // had no echo in 8 s. (Beside a flood printed as fast as it can, one key's
        // echo was not there in 8 s and the next took 5.5, once in some thirty runs
        // on a busy machine: taken to be this, not shown to be.)
        beside(Link{.name = "drip", .says = "a link of 100 KB/s, beside 4 KB printed every 10 ms", .rate = 100000, .held = 1000000, .width = 0, .cols = 80, .rows = 24,
                    .med = 350.0, .worst = 900.0, .still = 2500.0, .least = 0.4, .every = 10},
               "keep/places: ...nor behind a program there that prints a little at a time, all the time",
               "keep/places: ...which fills the link too");
        // ...nor behind one that prints a little more than the link carries: 4 KB every
        // 35 ms, 120 KB/s. Until a span has said what a link carries, 64 KiB may be on
        // its way, and such a program fills them a fifth of a second's worth a second:
        // with one mark in all of it the link was not known for four seconds, and a
        // key was behind up to 80 KB (macOS's CI at 0.6.8, where the program above
        // prints this slowly: a key's echo after 420 ms at the median, 611 at the
        // worst; here, with this program, 81 and 642).
        beside(Link{.name = "seep", .says = "a link of 100 KB/s, beside 4 KB printed every 35 ms", .rate = 100000, .held = 1000000, .width = 0, .cols = 80, .rows = 24,
                    .med = 350.0, .worst = 400.0, .still = 2500.0, .least = 0.4, .every = 35},
               "keep/places: ...nor behind one that prints a little more than the link carries: a link is known in a moment, not when 64 KiB are on its way",
               "keep/places: ...which fills the link too");
        // far as well as slow: every byte 40 ms on its way, each way. What is on its
        // way is the trip's worth and a moment's -- less, and the link stands empty
        // most of the time; the trip mistaken for a queue, and it carries nothing.
        // (A flood that outruns the link is one skip ahead after another, each owed
        // an ack that takes the round trip: the link is not full of such a flood,
        // and need not be -- what goes between two screens is scrolled past.)
        beside(Link{.name = "far", .says = "a link of 2 MB/s, 40 ms each way", .rate = 2000000, .held = 1000000, .width = 0, .cols = 80, .rows = 24,
                    .med = 220.0, .worst = 500.0, .still = 1500.0, .delay = 40, .least = 0.2},
               "keep/places: ...nor on a far one: a key's echo takes the round trip and little more",
               "keep/places: ...and the flood comes through that link too (what is on its way is the trip's worth, not a moment's)");
        // ...and far and fast: 8 MB/s, a quarter of a second each way, under a program
        // that prints 4 KB every ms. What that takes on its way is megabytes: with one
        // megabyte there at most (0.6.7) this link gave such a program 2 MB/s. No claim
        // of how much arrives: the keeper there takes seconds to find what a link this
        // long carries, and how many depends on the machine.
        beside(Link{.name = "long", .says = "a link of 8 MB/s, 250 ms each way, beside 4 KB printed every ms", .rate = 8000000, .held = 1000000, .width = 0, .cols = 80, .rows = 24,
                    .med = 900.0, .worst = 2000.0, .still = 2500.0, .delay = 250, .every = 1},
               "keep/places: ...nor on a far and fast one, beside a program that prints steadily",
               "keep/places: ...which keeps arriving");
        // a LAN, and lines as wide as a wide window, in colour: the flood outruns the
        // link, so dev skips ahead with screens (§7) -- and a screen with its history is
        // megabytes here, each one in front of every other tab's next byte
        beside(Link{.name = "lan", .says = "a link of 10 MB/s, lines 180 wide in colour", .rate = 10000000, .held = 1000000, .width = 180, .cols = 200, .rows = 50,
                    .med = 150.0, .worst = 300.0, .still = 500.0},
               "keep/places: ...nor behind a flood of wide lines, whose screen with its history is megabytes",
               "keep/places: ...which keeps arriving too (the tab is not left standing while the program prints)");
        // ...and a key typed into a tab there the moment its link has gone. Such a tab is
        // a socket in the window, and the keeper has closed its end: written as a pty
        // is, that was SIGPIPE, and the end of the window -- of this process, here.
        {
            w.send(ext::Reach{.name = "gone", .argv = {self_exe(), "--slow-link", "1000000", "1000000", raddr}});
            const bool up = until(none, {&w}, [&] {
                const auto p = w.place("gone");
                return p && p->state == S::up;
            }, 10000);
            std::string why;
            auto c = both && up ? kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = laddr, .place = "gone"}, &why)
                                : std::nullopt;
            bool closed = false;
            if (c) {
                Pty cp{c->pty};
                (void)cp.prelude();
                w.send(ext::Leave{.name = "gone"});
                (void)until(none, {&w}, [&] {
                    std::string got;
                    closed = !pty_read(cp.fd(), got, 5);
                    cp.write("typed as it went\r");
                    return closed;
                }, 5000);
                cp.write("typed after it had gone\r");
            }
            ok(closed, "keep/places: a key typed into a tab there as its link goes is a key lost, not the end of the window");
            if (!closed) std::printf("    (both %d, up %d, opened %d: %s)\n", both ? 1 : 0, up ? 1 : 0, c ? 1 : 0, why.c_str());
            (void)until(none, {&w}, [&] { return !w.place("gone").has_value(); }, 3000);
            end_there();
        }
        // ...and when the flood ends: skipped ahead with screens alone while it ran, the
        // tab has its history again -- every line the far keeper kept, none missing
        {
            // (a quarter of what a sanitizer build prints: at 10 MB/s such a build never
            // outran the link, nothing was skipped, and the claim below had no subject)
            constexpr long kRate = 2000000;
            w.send(ext::Reach{.name = "lan2", .argv = {self_exe(), "--slow-link", std::to_string(kRate), "1000000", raddr}});
            const bool up = until(none, {&w}, [&] {
                const auto p = w.place("lan2");
                return p && p->state == S::up;
            }, 10000);
            std::string why;
            constexpr long kLines = 250000;   // (some 50 MB: five seconds of this link, a fraction of one for the program)
            auto f = both && up ? kept::open(PtySpec{.cols = 200, .rows = 50, .shell = self_exe(), .args = {"--lines", std::to_string(kLines), "180"}},
                                             kept::Want{.address = laddr, .place = "lan2"}, &why)
                                : std::nullopt;
            if (f) {
                Pty fp{f->pty};
                toe::term::Model m{toe::term::Config{}, toe::Extent{200, 50}};
                (void)toe::term::feed_output(m, fp.prelude());
                std::size_t got_bytes = 0, resets = 0;
                const auto text = [&](std::int64_t r) {
                    std::string line;
                    for (const auto& c : m.screen.abs_row_cells(r)) line.push_back(c.cp > 0 && c.cp < 0x80 ? static_cast<char>(c.cp) : ' ');
                    while (!line.empty() && line.back() == ' ') line.pop_back();
                    return line.substr(0, line.find(" ="));
                };
                const auto whole = [&] {   // the last line on the screen, ten thousand above it, each the one after the last
                    const std::int64_t n = m.screen.total_rows();
                    if (m.screen.history_rows() < 10000) return false;
                    std::int64_t last = n - 1;
                    while (last > 0 && text(last).empty()) --last;
                    if (text(last) != "line " + std::to_string(kLines)) return false;
                    for (std::int64_t r = 0; r <= last; ++r)
                        if (text(r) != "line " + std::to_string(kLines - (last - r))) return false;
                    return true;
                };
                const auto t0 = Clock::now();
                auto quiet = t0;
                bool all = false;
                // (a minute: the flood ends when its program has printed it, and a build under a
                // sanitizer on a CI runner printed for 22 s of the 30 this waited)
                while (Clock::now() - t0 < std::chrono::seconds(60)) {
                    std::string got;
                    if (!pty_read(fp.fd(), got, 20)) break;
                    if (got.empty()) {
                        if (Clock::now() - quiet > std::chrono::milliseconds(400) && (all = whole())) break;
                        continue;
                    }
                    quiet = Clock::now();
                    fp.tee(got);
                    got_bytes += got.size();
                    for (std::size_t i = got.find("\x1b" "c"); i != std::string::npos; i = got.find("\x1b" "c", i + 2)) ++resets;
                    (void)toe::term::feed_output(m, got);
                }
                const double secs = std::chrono::duration<double>(Clock::now() - t0).count();
                std::printf("    (%ld lines 180 wide printed there, some %.0f MB; %.1f MB of it came over %ld MB/s in %.1f s, the screen started over %zu times; history here %d rows)\n",
                            kLines, static_cast<double>(kLines) * 190.0 / 1e6, static_cast<double>(got_bytes) / 1e6, kRate / 1000000, secs, resets, m.screen.history_rows());
                ok(all, "keep/places: a flood that outran the link has ended: the tab has its last line and all the history above it, none missing");
                if (!all) {
                    const std::int64_t n = m.screen.total_rows();
                    std::int64_t last = n - 1;
                    while (last > 0 && text(last).empty()) --last;
                    std::int64_t bad = -1;
                    for (std::int64_t r = 0; r <= last && bad < 0; ++r)
                        if (text(r) != "line " + std::to_string(kLines - (last - r))) bad = r;
                    std::printf("    (%lld rows; the first says \"%s\", the last \"%s\"; row %lld says \"%s\")\n", static_cast<long long>(n), text(0).c_str(), text(last).c_str(),
                                static_cast<long long>(bad), bad >= 0 ? text(bad).c_str() : "");
                }
                // (fewer bytes than were printed: the history with each skip would be megabytes
                // more than that, 96 times over. Not "under four fifths of it": how much a flood
                // outruns the link is how fast this build prints -- under ASan on a CI runner
                // 41.8 of 48 MB came, the screen started over 96 times)
                ok(resets >= 2 && (mixed || static_cast<double>(got_bytes) < static_cast<double>(kLines) * 190.0),
                   "keep/places: ...having been skipped ahead while it ran (the screen alone each time, the history once at the end)");
                fp.end();
            } else {
                ok(false, "keep/places: a flood that outran the link has ended: the tab has its last line and all the history above it, none missing");
                std::printf("    (both %d, up %d: %s)\n", both ? 1 : 0, up ? 1 : 0, why.c_str());
            }
            w.send(ext::Leave{.name = "lan2"});
            (void)until(none, {&w}, [&] { return !w.place("lan2").has_value(); }, 3000);
            end_there();
        }
        // ...and a link that never carried more than a screenful now and then: a
        // prompt, a build's last lines, a screen redrawn. That says little of what it
        // carries and is no full link. The keeper there took 4 KB at once on an empty
        // link for one (by the amount alone), said "it carries 1 KB/s", and had 8 KB
        // on its way at most from then on: what a flood, or a screen with its
        // history, then had to find the link's speed from.
        {
            const std::string log = raddr + ".log";
            const auto said = [&] {   // what dev's keeper said its links carry, a line each
                std::vector<std::string> r;
                std::ifstream in{log};
                for (std::string line; std::getline(in, line);)
                    if (const auto at = line.find("it carries "); at != std::string::npos) r.push_back(line.substr(at));
                return r;
            };
            const std::size_t before = said().size();
            constexpr long kRate = 2000000;
            w.send(ext::Reach{.name = "idle", .argv = {self_exe(), "--slow-link", std::to_string(kRate), "1000000", raddr, "40"}});
            const bool up = until(none, {&w}, [&] {
                const auto p = w.place("idle");
                return p && p->state == S::up;
            }, 10000);
            // six programs there, one after another, each printing sixty wide lines at
            // once and nothing more: some 10 KB on an empty link, a few times a second
            std::string why;
            std::size_t came = 0, opened_n = 0;
            for (int i = 0; i < 6 && both && up; ++i) {
                auto c = kept::open(PtySpec{.cols = 200, .rows = 50, .shell = self_exe(), .args = {"--lines", "60", "150"}}, kept::Want{.address = laddr, .place = "idle"}, &why);
                if (!c) break;
                ++opened_n;
                Pty cp{c->pty};
                std::size_t its = cp.prelude().size();
                // (all sixty lines of it, however slowly this build starts a program, then a moment more)
                auto until_at = Clock::now() + std::chrono::seconds(8);
                for (bool whole = false; Clock::now() < until_at;) {
                    std::string got;
                    (void)pty_read(cp.fd(), got, 5);
                    cp.tee(got);
                    its += got.size();
                    if (!whole && its >= 60 * 150) {
                        whole = true;
                        until_at = Clock::now() + std::chrono::milliseconds(300);
                    }
                }
                came += its;
                cp.end();
            }
            {
                std::vector<std::string> lines = said();
                lines.erase(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(std::min(before, lines.size())));
                bool slow = false;
                for (const std::string& l : lines) slow = slow || std::strtod(l.c_str() + 11, nullptr) * 1e3 < static_cast<double>(kRate) / 4.0;
                ok(opened_n == 6 && came >= 6 * 60 * 150 && !slow, "keep/places: a link that only ever carried a screenful now and then is not taken for one that carries no more");
                std::printf("    (%zu programs' sixty wide lines each over a link of %ld MB/s, 40 ms each way, %zu bytes; the keeper there: %s%s%s)\n", opened_n, kRate / 1000000, came,
                            lines.empty() ? "said nothing of what it carries" : lines.back().c_str(), why.empty() ? "" : "; ", why.c_str());
            }
            w.send(ext::Leave{.name = "idle"});
            (void)until(none, {&w}, [&] { return !w.place("idle").has_value(); }, 3000);
            end_there();
        }
        // ...and a second link. One link is one stream: a packet lost in it holds
        // every tab's bytes behind it until it is sent again, whatever the keepers
        // do about what is on its way. So a tab that floods beside another goes by
        // a link of its own (the place's command, run once more) and comes back when
        // it is quiet -- every byte of it once and in order across each change, and
        // every key typed into it meanwhile. The far keeper knows nothing of it: it
        // gives a tab to the link that asked last.
        {
            const std::string taddr = address("twohere");
            const bool raw = std::filesystem::exists("/bin/sh") && !plat::find_program("stty").empty();
            const bool here = raw && both && keep::ensure(taddr);
            Win w2 = here ? hello(taddr) : Win{};
            const Step none2 = [&] {
                (void)w2.conn.flush();
                std::string b;
                if (w2.conn.read_wait(b, 5) > 0) w2.in.feed(b);
            };
            constexpr long kRate = 8000000;
            // (100 ms each way: keys typed as the second link dies are on their way in it, and
            // die with it; and when the tab changes links, a quarter of a megabyte of it is
            // still to come by the old one -- more than the new one's first acks cover)
            if (here) w2.send(ext::Reach{.name = "two", .argv = {self_exe(), "--slow-link", std::to_string(kRate), "1000000", raddr, "100"}});
            const bool up = here && until(none2, {&w2}, [&] {
                const auto p = w2.place("two");
                return p && p->state == S::up;
            }, 10000);
            std::string why;
            std::optional<kept::Taken> f, q;
            if (up) {
                // (a program that says back exactly what it is told: no echo of the tty's, no lines)
                f = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = "/bin/sh", .args = {"-c", "stty raw -echo; printf ready; exec \"$0\" --cat", self_exe()}},
                               kept::Want{.address = taddr, .place = "two"}, &why);
                q = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = taddr, .place = "two"}, &why);
            }
            if (!raw) {
                ok(true, "keep/places: a tab that floods beside another goes by a second link (not checked: no sh or stty here)");
            } else if (f && q) {
                Pty fp{f->pty}, qp{q->pty};
                std::string out = fp.prelude(), sent, quiet = qp.prelude();
                // (while `timing`: the longest wait for more of the flood, with more of it due)
                bool timing = false;
                auto last_came = Clock::now();
                double worst_wait = 0.0;
                const auto read = [&](int ms) {
                    (void)fp.flush();
                    (void)qp.flush();
                    std::size_t all = 0;
                    for (std::size_t took = 0; took < (512u << 10);) {
                        std::string got;
                        if (!pty_read(fp.fd(), got, 0) || got.empty()) break;
                        fp.tee(got);
                        took += got.size();
                        all += got.size();
                        out += got;
                    }
                    if (all != 0) {
                        const auto now = Clock::now();
                        if (timing) worst_wait = std::max(worst_wait, std::chrono::duration<double, std::milli>(now - last_came).count());
                        last_came = now;
                    }
                    std::string got;
                    (void)pty_read(qp.fd(), got, ms);
                    qp.tee(got);
                    quiet += got;
                };
                const auto t_ready = Clock::now();
                while (out.find("ready") == std::string::npos && Clock::now() - t_ready < std::chrono::seconds(10)) read(5);
                const bool ready = out.find("ready") != std::string::npos;
                std::uint64_t n = 0;
                const auto say = [&](std::size_t bytes) {   // the next of what is typed: numbered, so a byte lost or twice shows where
                    std::string chunk;
                    while (chunk.size() < bytes) {
                        char rec[32];
                        std::snprintf(rec, sizeof rec, "<%010llu>", static_cast<unsigned long long>(n++));
                        chunk += rec;
                    }
                    fp.write(chunk);
                    sent += chunk;
                };
                const auto type_for = [&](int ms, std::size_t bytes, int every_ms) {
                    const auto end = Clock::now() + std::chrono::milliseconds(ms);
                    for (auto next = Clock::now(); Clock::now() < end;) {
                        if (Clock::now() >= next) {
                            say(bytes);
                            next += std::chrono::milliseconds(every_ms);
                        }
                        read(1);
                    }
                };
                int keys = 0;
                const auto key = [&] {   // the other tab, typed into meanwhile: it stays on the first link, and answers
                    const std::string mark = "q" + std::to_string(100 + keys++) + "!";
                    qp.write(mark);
                };
                const auto count = [&](std::string_view what) {   // lines of the keeper's log here that say so
                    std::size_t c = 0;
                    std::ifstream in{taddr + ".log"};
                    for (std::string line; std::getline(in, line);) c += line.find(what) != std::string::npos ? 1 : 0;
                    return c;
                };
                constexpr std::string_view kMade = "a second link, for the tabs that print most (pid ", kWent = "it goes by the second link";
                /// Type the flood until the log says `what` `n` times (or `ms` have gone).
                const auto flood_until = [&](std::string_view what, std::size_t n, int ms) {
                    for (const auto end = Clock::now() + std::chrono::milliseconds(ms); Clock::now() < end && count(what) < n;) type_for(100, 12000, 10);
                    return count(what) >= n;
                };
                bool upgraded = false, killed = false, again = false;
                double caught_ms = -1.0;
                if (ready) {
                    last_came = Clock::now();
                    timing = true;
                    type_for(2500, 12000, 10);   // 1.2 MB a second: a flood, and what makes it typed all the while
                    // ...which keeps coming while it changes links. (It stood still: the new
                    // link was never acked for what the old one had brought, the keeper there
                    // waited, and three seconds on the tab was "quiet" and went back.)
                    {
                        const auto t0 = Clock::now();
                        while (out.size() < 5 + sent.size() && Clock::now() - t0 < std::chrono::seconds(8)) read(2);
                        if (out.size() >= 5 + sent.size()) caught_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                    }
                    timing = false;
                    key();
                    type_for(4500, 12, 50);      // quiet: back on the first link, keys still going
                    key();
                    (void)flood_until(kWent, 2, 4000);   // and a flood again: the second link is there already
                    type_for(500, 12000, 10);
                    // the keeper here becomes a new binary under it: the second link does not
                    // carry over (its tab is asked of the first, from where it stood, with the
                    // keys of the last moments), and the new image makes its own
                    std::string said;
                    upgraded = keep::request_upgrade(taddr, &said);
                    if (!upgraded) std::printf("    (not upgraded: %s)\n", said.c_str());
                    again = flood_until(kWent, 3, 6000);
                    type_for(500, 12000, 10);
                    // ...and the second link's command dies under the flood (as its network
                    // would): the tab goes on by the first
                    {
                        std::ifstream in{taddr + ".log"};
                        pid_t pid = 0;
                        for (std::string line; std::getline(in, line);)
                            if (const auto at = line.find(kMade); at != std::string::npos) pid = static_cast<pid_t>(std::strtol(line.c_str() + at + kMade.size(), nullptr, 10));
                        killed = pid > 0 && ::kill(pid, SIGKILL) == 0;
                    }
                    type_for(1500, 12000, 10);
                    key();
                    const auto t_end = Clock::now();
                    while (out.size() < 5 + sent.size() && Clock::now() - t_end < std::chrono::seconds(20)) read(5);
                    for (int i = 0; i < 100; ++i) read(2);   // (nothing more may come)
                }
                const std::size_t at = out.find("ready");
                const std::string_view came = at == std::string::npos ? std::string_view{} : std::string_view{out}.substr(at + 5);
                std::size_t same = 0;
                while (same < came.size() && same < sent.size() && came[same] == sent[same]) ++same;
                const std::size_t made = count(kMade), went = count(kWent), back = count("back on the first link"), dropped = count("its second link dropped"),
                                  resent = count("sent again"), never = count("never arrived");
                std::printf("    (%.1f MB typed into a tab there that says it back, 1.2 MB/s, then little, then 1.2 MB/s again, over a link of %ld MB/s, 100 ms each way; %zu bytes came back, "
                            "the first %zu as typed; the keeper here made a second link %zu times, the tab went by it %zu times and came back %zu times; that link dropped %zu times, "
                            "and keys that went with a link were sent again %zu times (and %zu times were not); the first flood was all back %.0f ms after the last of it was typed, and never waited "
                            "more than %.0f ms for more of it)\n",
                            static_cast<double>(sent.size()) / 1e6, kRate / 1000000, came.size(), same, made, went, back, dropped, resent, never, caught_ms, worst_wait);
                ok(ready && !sent.empty() && came == sent,
                   "keep/places: a tab that floods beside another changes links and back, its keeper here is replaced in place, its second link dies: every byte of it once "
                   "and in order, every key typed into it meanwhile");
                if (came != sent && same < came.size())
                    std::printf("    (at %zu it says \"%s\", where \"%s\" was typed)\n", same, std::string{came.substr(same, 40)}.c_str(),
                                std::string{std::string_view{sent}.substr(same, 40)}.c_str());
                if (came != sent) {   // what the keeper here said of the place meanwhile: which change of links it was
                    std::ifstream in{taddr + ".log"};
                    int shown = 0;
                    for (std::string line; shown < 60 && std::getline(in, line);)
                        if (line.find("place two") != std::string::npos) std::printf("      %s\n", line.substr(0, 240).c_str()), ++shown;
                }
                ok(mixed || (made >= 2 && went >= 3 && back >= 1 && upgraded && again),
                   "keep/places: ...by a second link to its place while it floods, by the first again when it is quiet, and by a second link of the new keeper's after that");
                ok(mixed || (killed && dropped >= 1), "keep/places: ...and by the first when the second link dies under it");
                // (and is not held to a window's worth a round trip: 128 KiB every 200 ms was 640 KB/s
                // of the 1.2 MB/s typed, on a link of 8 -- 2.5 to 2.8 s behind when the typing stopped,
                // by arithmetic and on any machine; 0.2 to 0.9 s now, between two keepers that both know)
                ok(caught_ms >= 0.0 && (mixed || caught_ms < 2000.0) && worst_wait < 2000.0,
                   "keep/places: ...and it does not stand still when it changes links: more of the flood keeps coming, as fast as it is typed");
                ok(keys == 3 && quiet.find("q100!") != std::string::npos && quiet.find("q101!") != std::string::npos && quiet.find("q102!") != std::string::npos,
                   "keep/places: ...and the tab beside it answers its keys all the while");
                fp.end();
                qp.end();
            } else {
                ok(false, "keep/places: a tab that floods beside another changes links and back, its keeper here is replaced in place, its second link dies: every byte of it once "
                          "and in order, every key typed into it meanwhile");
                std::printf("    (both %d, here %d, up %d: %s)\n", both ? 1 : 0, here ? 1 : 0, up ? 1 : 0, why.c_str());
            }
            if (here) {
                w2.send(ext::Leave{.name = "two"});
                (void)until(none2, {&w2}, [&] { return !w2.place("two").has_value(); }, 3000);
                end_there();
            }
            // ...which is what it is for. A link that loses a packet stands still until
            // it is sent again, with every tab's bytes behind it: here one that carries
            // nothing for 1.2 s after every megabyte of a flood. By one link, a key's
            // echo in the tab beside the flood waits out what is left of that; by two,
            // the flood's link stands still and the other does not (it carries little,
            // and loses little).
            if (here) {
                struct Echo { double med = 1e9, worst = 1e9; std::size_t n = 0; double mbs = 0.0; };
                const auto lossy = [&](const std::string& addr, Win& win, const Step& turn, const char* name, bool second) {
                    Echo e;
                    win.send(ext::Reach{.name = name, .argv = {self_exe(), "--slow-link", "8000000", "1000000", raddr, "5", "1000000", "1200"}});
                    const bool reached = until(turn, {&win}, [&] {
                        const auto p = win.place(name);
                        return p && p->state == S::up;
                    }, 10000);
                    std::string said;
                    auto fl = reached ? kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--lines", "400000000"}}, kept::Want{.address = addr, .place = name}, &said)
                                      : std::nullopt;
                    auto ct = fl ? kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = addr, .place = name}, &said) : std::nullopt;
                    if (fl && ct) {
                        Pty fp{fl->pty}, cp{ct->pty};
                        (void)fp.prelude();
                        (void)cp.prelude();
                        std::size_t flooded = 0;
                        const auto run_for = [&](int ms, std::string* echo = nullptr) {
                            for (const auto end = Clock::now() + std::chrono::milliseconds(ms); Clock::now() < end;) {
                                for (std::size_t took = 0; took < (256u << 10);) {
                                    std::string got;
                                    if (!pty_read(fp.fd(), got, 0) || got.empty()) break;
                                    fp.tee(got);
                                    took += got.size();
                                    flooded += got.size();
                                }
                                std::string got;
                                (void)pty_read(cp.fd(), got, 2);
                                cp.tee(got);
                                if (echo != nullptr) *echo += got;
                            }
                        };
                        const auto went = [&] {
                            std::size_t c = 0;
                            std::ifstream in{addr + ".log"};
                            for (std::string line; std::getline(in, line);)
                                c += line.find(std::string{"place "} + name + ": tab") != std::string::npos && line.find("it goes by the second link") != std::string::npos ? 1 : 0;
                            return c;
                        };
                        // the flood under way (and, by two links, on its own)
                        for (const auto end = Clock::now() + std::chrono::seconds(second ? 15 : 3); Clock::now() < end && !(second && went() != 0);) run_for(100);
                        run_for(500);
                        const std::size_t f0 = flooded;
                        const auto t0 = Clock::now();
                        std::vector<double> lat;
                        for (int i = 0; i < 20; ++i) {
                            const std::string mark = "k" + std::to_string(100 + i) + "!";
                            std::string echo;
                            const auto kt = Clock::now();
                            cp.write(mark);
                            while (echo.find(mark) == std::string::npos && Clock::now() - kt < std::chrono::seconds(5)) run_for(2, &echo);
                            if (echo.find(mark) != std::string::npos) lat.push_back(std::chrono::duration<double, std::milli>(Clock::now() - kt).count());
                            run_for(40 + (i * 37) % 61);   // (not in step with the link's stops)
                        }
                        e.mbs = static_cast<double>(flooded - f0) / 1e6 / std::max(std::chrono::duration<double>(Clock::now() - t0).count(), 1e-3);
                        std::ranges::sort(lat);
                        e.n = lat.size();
                        if (!lat.empty()) {
                            e.med = lat[lat.size() / 2];
                            e.worst = lat.back();
                        }
                        fp.end();
                        cp.end();
                    } else {
                        std::printf("    (%s: reached %d: %s)\n", name, reached ? 1 : 0, said.c_str());
                    }
                    win.send(ext::Leave{.name = name});
                    (void)until(turn, {&win}, [&] { return !win.place(name).has_value(); }, 3000);
                    end_there();
                    return e;
                };
                const Echo one = lossy(laddr, w, none, "lossy1", false), two = lossy(taddr, w2, none2, "lossy2", true);
                std::printf("    (a link of 8 MB/s that carries nothing for 1.2 s after every megabyte of a flood: a key's echo in the tab beside one, by one link: median %.0f ms, worst %.0f ms, "
                            "%zu of 20, the flood at %.2f MB/s; by two: median %.0f ms, worst %.0f ms, %zu of 20, the flood at %.2f MB/s)\n",
                            one.med, one.worst, one.n, one.mbs, two.med, two.worst, two.n, two.mbs);
                // (half a stop: a sanitizer build on a busy machine took 358 ms for an echo with no stop in it)
                ok(two.n == 20 && two.worst < 600.0, "keep/places: a link that stands still under a flood (a lost packet) does not hold the tab beside it: that one is on the place's other link");
                ok(mixed || (one.n == 20 && one.worst > two.worst), "keep/places: ...where by one link its keys waited the stop out");
                w2.send(thp::Bye{});
                (void)until(none2, {&w2}, [] { return false; }, 100);
            }
        }
        w.send(thp::Bye{});
        (void)until(none, {&w}, [] { return false; }, 100);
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

    // ── two machines on one far keeper: neither takes the other's tab unasked ──
    {
        const std::string raddr = address("dev5"), aaddr = address("laptop"), baddr = address("desk");
        Keeper dev{Options{.address = raddr, .place = "dev5", .ring = 64u << 10, .linger_ms = -1}};
        Keeper ka{Options{.address = aaddr, .ring = 64u << 10, .linger_ms = -1}};
        Keeper kb{Options{.address = baddr, .ring = 64u << 10, .linger_ms = -1}};
        const Step step = [&] {
            (void)dev.step(1);
            (void)ka.step(1);
            (void)kb.step(1);
        };
        Win a = hello(aaddr), b = hello(baddr);
        (void)until(step, {&a, &b}, [&] { return a.last<thp::Tabs>() && b.last<thp::Tabs>(); }, 3000);
        a.send(ext::Reach{.name = "dev5", .argv = stdio_to(raddr)});
        b.send(ext::Reach{.name = "dev5", .argv = stdio_to(raddr)});
        const bool up = until(step, {&a, &b}, [&] {
            return a.place("dev5") && a.place("dev5")->state == S::up && b.place("dev5") && b.place("dev5")->state == S::up;
        }, 10000);
        a.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = cat(), .place = "dev5"});
        (void)until(step, {&a, &b}, [&] { return has_opened(a, 1); }, 5000);
        const thp::TabId ta = opened(a, 1);
        a.send(thp::Attach{.tab = ta, .cols = 80, .rows = 24, .formats = {"vt"}});
        // listed as it opens, shown once dev has the attach: two messages,
        // and a busy machine lets the other keeper see the first alone
        const bool listed = until(step, {&a, &b}, [&] {
            const auto tabs = b.tabs_at("dev5");
            return !tabs.empty() && tabs.front().state == thp::TabInfo::State::shown;
        }, 5000);
        ok(up && ta != thp::TabId::none && listed,
           "keep/places: two machines reach dev: the other lists a tab opened on one, as shown (not free to take)");
        bool all = up && ta != thp::TabId::none;
        for (int i = 0; i < 6 && all; ++i) {   // the other machine's relay is up all along: the keys and echoes go on
            const std::string k = "key-" + std::to_string(i);
            a.send(thp::In{.tab = ta, .data = {k + "\r"}});
            all = until(step, {&a, &b}, [&] { return a.seen(ta).find(k) != std::string::npos; }, 3000);
        }
        ok(all, "keep/places: ...and does not take it: every key typed on the first echoes back there");
        // a window on the other machine asks for it: it is had there now
        const thp::TabId tb = listed ? thp::TabId{b.tabs_at("dev5").front().id} : thp::TabId::none;
        b.send(thp::Attach{.tab = tb, .cols = 80, .rows = 24, .formats = {"vt"}});
        b.send(thp::In{.tab = tb, .data = {"from-desk\r"}});
        const bool there = until(step, {&a, &b}, [&] { return text_of(b.seen(tb)).find("from-desk") != std::string::npos; }, 5000);
        ok(there && text_of(b.seen(tb)).find("key-5") != std::string::npos,
           "keep/places: a window on the other machine attaching takes it there, screen and all, and its keys go");
        const auto has = [](const std::optional<ext::PlaceInfo>& p, thp::TabId t) {
            return p && std::ranges::find(p->elsewhere, static_cast<std::uint64_t>(t)) != p->elsewhere.end();
        };
        ok(there && until(step, {&a, &b}, [&] { return has(a.place("dev5"), ta); }, 3000),
           "keep/places: ...the first machine's keeper says so (places: elsewhere), so its window can");
        // the first window takes it back by asking (its card's take back)
        a.send(ext::Take{.tab = static_cast<std::uint64_t>(ta)});
        ok(until(step, {&a, &b}, [&] { return !has(a.place("dev5"), ta) && has(b.place("dev5"), tb); }, 5000),
           "keep/places: ...take: the first follows it again, and now the other's keeper says it went elsewhere");
        b.send(ext::Take{.tab = static_cast<std::uint64_t>(tb)});   // and back to the other, then typing on the first (below)
        (void)until(step, {&a, &b}, [&] { return has(a.place("dev5"), ta); }, 5000);
        // typing on the first takes it back (the window you last typed in)
        a.send(thp::In{.tab = ta, .data = {"back-on-laptop\r"}});
        ok(until(step, {&a, &b}, [&] { return a.seen(ta).find("back-on-laptop") != std::string::npos; }, 5000),
           "keep/places: ...and typing on the first takes it back, its keys not lost");
        a.send(thp::End{.tab = ta});
        (void)until(step, {&a, &b}, [&] { return a.ended.contains(static_cast<std::uint64_t>(ta)); }, 5000);
        a.send(ext::Leave{.name = "dev5"});
        b.send(ext::Leave{.name = "dev5"});
        (void)until(step, {&a, &b}, [] { return false; }, 100);
    }

    // ── the link dies and dev is not told (a laptop asleep, another network): no goodbye, no EOF ──
    if (const auto running = proc_ids(); !running.empty() && std::filesystem::exists("/bin/sh")) {
        const std::string raddr = address("dev9"), laddr = address("here9");
        Keeper dev{Options{.address = raddr, .place = "dev9", .ring = 64u << 10, .linger_ms = -1}};
        Keeper here{Options{.address = laddr, .ring = 64u << 10, .linger_ms = -1}};
        const Step step = [&] {
            (void)dev.step(1);
            (void)here.step(1);
        };
        Win w = hello(laddr);
        // the bridge is the shell's child: this keeper ends the shell, and dev's end of the link stays open
        w.send(ext::Reach{.name = "dev9", .argv = {"/bin/sh", "-c", "exec 3<&0; \"$0\" keep --stdio --address \"$1\" <&3 & wait", self_exe(), raddr}});
        const auto up = [&] { return w.place("dev9") && w.place("dev9")->state == S::up; };
        (void)until(step, {&w}, up, 10000);
        w.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = cat(), .place = "dev9"});
        (void)until(step, {&w}, [&] { return has_opened(w, 1); }, 5000);
        const thp::TabId t = opened(w, 1);
        w.send(thp::Attach{.tab = t, .cols = 80, .rows = 24, .formats = {"vt"}});
        w.send(thp::In{.tab = t, .data = {"before\r"}});
        const bool typed = until(step, {&w}, [&] { return w.seen(t).find("before") != std::string::npos; }, 5000);
        w.send(thp::Open{.req = 2, .cols = 80, .rows = 24, .argv = cat(), .place = "dev9"});
        (void)until(step, {&w}, [&] { return has_opened(w, 2); }, 5000);
        const std::size_t links = dev.links();
        pid_t bridge = 0;
        for (const pid_t p : proc_ids())
            if (const auto argv = proc_argv(p); argv.size() > 2 && argv[1] == "keep" && std::ranges::find(argv, raddr) != argv.end()) bridge = p;
        if (bridge > 0) (void)::kill(bridge, SIGSTOP);
        w.send(thp::End{.tab = opened(w, 2)});   // closed here before anybody knows the link is dead
        const bool down = typed && bridge > 0 && until(step, {&w}, [&] { return !up(); }, 25000);
        const bool back = down && until(step, {&w}, up, 10000);
        // dev lets the dead link go, so the tab is ours again with nobody asking for it
        const bool let_go = back && until(step, {&w}, [&] { return dev.links() == links && w.place("dev9")->elsewhere.empty(); }, 8000);
        ok(let_go, "keep/places: a link that died without a word is let go by dev too: its tab is shown here again by itself, not \"on another computer\"");
        if (!let_go) std::printf("    (typed %d, bridge %d, down %d, back %d; %zu links at dev, %zu before)\n", typed ? 1 : 0, static_cast<int>(bridge), down ? 1 : 0, back ? 1 : 0, dev.links(), links);
        w.send(thp::In{.tab = t, .data = {"after\r"}});
        ok(let_go && until(step, {&w}, [&] { return w.seen(t).find("after") != std::string::npos; }, 5000), "keep/places: ...and what is typed goes there");
        if (bridge > 0) (void)::kill(bridge, SIGKILL);
        ok(let_go && until(step, {&w}, [&] { return dev.tabs() == 1 && w.tabs_at("dev9").size() == 1; }, 5000),
           "keep/places: ...a tab closed while the link was dying ends there, and does not come back");
        if (dev.tabs() != 1) std::printf("    (%zu tabs at dev, %zu of them listed here)\n", dev.tabs(), w.tabs_at("dev9").size());
        w.send(thp::End{.tab = t});
        (void)until(step, {&w}, [&] { return dev.tabs() == 0; }, 5000);
        w.send(thp::Open{.req = 3, .cols = 80, .rows = 24, .argv = cat(), .place = "dev9"});
        w.send(ext::Leave{.name = "dev9"});
        ok(until(step, {&w}, [&] { return has_opened(w, 3); }, 2000) && opened(w, 3) == thp::TabId::none,
           "keep/places: a place left with a tab still opening there: its window is told at once, not left waiting");
        (void)until(step, {&w}, [] { return false; }, 100);
    }

    // ── two machines that reach each other: each lists the other's own tabs, once ──
    {
        const std::string aaddr = address("loop-a"), baddr = address("loop-b");
        Keeper ka{Options{.address = aaddr, .ring = 64u << 10, .linger_ms = -1}};
        Keeper kb{Options{.address = baddr, .ring = 64u << 10, .linger_ms = -1}};
        const Step step = [&] {
            (void)ka.step(1);
            (void)kb.step(1);
        };
        Win a = hello(aaddr), b = hello(baddr);
        (void)until(step, {&a, &b}, [&] { return a.last<thp::Tabs>() && b.last<thp::Tabs>(); }, 3000);
        a.send(ext::Reach{.name = "b", .argv = stdio_to(baddr)});
        b.send(ext::Reach{.name = "a", .argv = stdio_to(aaddr)});
        a.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = cat()});
        b.send(thp::Open{.req = 1, .cols = 80, .rows = 24, .argv = cat()});
        const auto count = [](const Win& w) { return w.last<thp::Tabs>() != nullptr ? w.last<thp::Tabs>()->list.size() : std::size_t{0}; };
        const bool both = until(step, {&a, &b}, [&] { return a.tabs_at("b").size() == 1 && b.tabs_at("a").size() == 1; }, 10000);
        (void)until(step, {&a, &b}, [&] { return count(a) > 2 || count(b) > 2; }, 700);   // (0.6.0: a copy of a copy every few ms)
        ok(both && count(a) == 2 && count(b) == 2, "keep/places: two machines that reach each other list each other's tab once, not its copies round and round");
        if (count(a) != 2 || count(b) != 2) std::printf("    (%zu here, %zu there)\n", count(a), count(b));
        // this computer by another name: no link, and it says why
        a.send(ext::Reach{.name = "me", .argv = stdio_to(aaddr)});
        const bool self = until(step, {&a, &b}, [&] { return a.place("me") && a.place("me")->state == S::failed; }, 10000);
        ok(self && a.place("me")->detail == "it is this computer" && count(a) == 2, "keep/places: ...and a name that leads back to this computer is not linked");
        for (Win* w : {&a, &b})
            for (const auto& i : w->last<thp::Tabs>()->list)
                if (i.place.empty()) w->send(thp::End{.tab = thp::TabId{i.id}});
        a.send(ext::Leave{.name = "b"});
        b.send(ext::Leave{.name = "a"});
        (void)until(step, {&a, &b}, [] { return false; }, 100);
    }

    // ── a tab open in a window on dev: listed here by name, asked for, let go ──
    {
        const std::string raddr = address("dev6"), laddr = address("here6");
        const bool dev_up = keep::ensure(raddr);   // a process: its window's handoff is answered while this thread waits on it
        Keeper here{Options{.address = laddr, .ring = 64u << 10, .linger_ms = -1}};
        const Step step = [&] { (void)here.step(1); };
        std::string why;
        auto t = dev_up ? kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = raddr}, &why)
                        : std::nullopt;
        std::optional<Pty> p;   // dev's window: it reads the pty itself
        std::string seen;
        const auto read_for = [&](std::string_view what) {
            const auto end = Clock::now() + std::chrono::seconds(5);
            while (p && seen.find(what) == std::string::npos && Clock::now() < end) {
                step();
                std::string got;
                (void)pty_read(p->fd(), got, 2);
                p->tee(got);
                seen += got;
            }
            return seen.find(what) != std::string::npos;
        };
        if (t) {
            p.emplace(t->pty);
            p->write("on-dev\r");
        }
        const bool typed = t && read_for("on-dev");
        Win y = hello(raddr, {std::string{ext::kYieldCap}});   // ...and hears of a tab wanted elsewhere, as hand's window does
        Win w = hello(laddr);
        w.send(ext::Reach{.name = "dev6", .argv = stdio_to(raddr)});
        const auto open = [&] {
            const auto pl = w.place("dev6");
            return pl && pl->state == S::up ? pl->open : std::vector<ext::OpenTab>{};
        };
        const auto yields = [&] { return std::ranges::count_if(y.got, [](const ext::Down& m) { return std::holds_alternative<ext::Yield>(m); }); };
        const bool listed = typed && until(step, {&w, &y}, [&] { return open().size() == 1; }, 10000);
        ok(listed && (!open().front().cwd.empty() || proc_cwd(self_pid()).empty()),
           "keep/places: a tab open in a window on dev is listed here to be brought, with the folder it is in");
        if (!listed) std::printf("    (dev %d, its tab %d [%s], typed %d)\n", dev_up ? 1 : 0, t ? 1 : 0, why.c_str(), typed ? 1 : 0);
        const thp::TabId lt = listed ? thp::TabId{open().front().tab} : thp::TabId::none;
        // a window here attaches it: dev's window is asked to let go. It does not (asleep, busy): nothing is taken from it
        w.send(thp::Attach{.tab = lt, .cols = 80, .rows = 24, .formats = {"vt"}});
        const bool asked = listed && until(step, {&w, &y}, [&] { return yields() == 1; }, 5000);
        if (p) p->write("still-mine\r");
        ok(asked && read_for("still-mine"), "keep/places: a window here asks for it: the window there is asked to let go, and keeps the tab until it does");
        // ...refused in time: the tab is listed as open there again, and asking again (the card's enter) asks again
        const bool tried = asked && until(step, {&w, &y}, [&] { return open().empty(); }, 2000);
        const auto t0 = Clock::now();
        const bool stays = tried && until(step, {&w, &y}, [&] { return open().size() == 1; }, 8000);
        const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        {   // why, across the machines: dev's keeper's words, on the place, counted (a window here says each once)
            const auto pl6 = w.place("dev6");
            ok(stays && pl6 && pl6->refusals == 1 && pl6->refused_tab == static_cast<std::uint64_t>(lt) && pl6->refused.find("did not let go") != std::string::npos,
               "keep/places: ...and why is said here, in dev's words: the window that has it did not let go");
            if (pl6 && pl6->refusals != 1) std::printf("    (refusals %u, tab %llu, said \"%s\")\n", pl6->refusals, static_cast<unsigned long long>(pl6->refused_tab), pl6->refused.c_str());
        }
        w.send(ext::Take{.tab = static_cast<std::uint64_t>(lt)});
        const bool again = stays && until(step, {&w, &y}, [&] { return yields() >= 2; }, 5000);
        ok(again && waited < 5000, "keep/places: ...a window that never answers is not waited on for long: the tab stays there, and can be asked for again");
        if (!again) std::printf("    (tried %d, stays %d after %lld ms, asked %lld times)\n", tried ? 1 : 0, stays ? 1 : 0, static_cast<long long>(waited), static_cast<long long>(yields()));
        {   // the ask names the computer that asks; a window whose ear comes up while the ask waits still hears it
            const std::string me = proc::host_name().substr(0, 64);
            std::string by = "?";
            for (const ext::Down& m : y.got)
                if (const auto* q = std::get_if<ext::Yield>(&m)) by = q->by;
            Win late = hello(raddr, {std::string{ext::kYieldCap}});
            const bool heard = again && until(step, {&w, &y, &late}, [&] {
                return std::ranges::any_of(late.got, [](const ext::Down& m) { return std::holds_alternative<ext::Yield>(m); });
            }, 2000);
            ok(again && by == me && heard, "keep/places: ...the window there is told which computer asks, and one that starts listening while the ask waits hears it too");
            if (!(by == me && heard)) std::printf("    (asked by \"%s\", this is \"%s\", heard late %d)\n", by.c_str(), me.c_str(), heard ? 1 : 0);
            late.send(thp::Bye{});
        }
        w.send(thp::Size{.tab = lt, .cols = 91, .rows = 33});   // the window here is resized while its ask waits
        (void)until(step, {&w, &y}, [] { return false; }, 100);
        p.reset();   // it lets go (hand's window: its screen to the keeper, then the pty)
        const bool came = again && until(step, {&w, &y}, [&] { return text_of(w.seen(lt)).find("still-mine") != std::string::npos; }, 8000);
        w.send(thp::In{.tab = lt, .data = {"from-here\r"}});
        const bool echo = came && until(step, {&w, &y}, [&] { return text_of(w.seen(lt)).find("from-here") != std::string::npos; }, 5000);
        ok(came && echo, "keep/places: ...let go, it is here: its screen, and what is typed here");
        {
            const auto st = keep::status(raddr);
            const bool sized = echo && st && st->tabs.size() == 1 && st->tabs.front().cols == 91 && st->tabs.front().rows == 33;
            ok(sized, "keep/places: ...at the size the window here has by then: one said while the ask waited is the size its program draws for");
            if (!sized && st && !st->tabs.empty()) std::printf("    (%ux%u there, 91x33 here)\n", st->tabs.front().cols, st->tabs.front().rows);
        }
        ok(echo && until(step, {&w, &y}, [&] { return open().empty(); }, 3000), "keep/places: ...and is no longer listed as open there");
        {   // dev's windows are told its tab is on this computer, by name
            const std::string me = proc::host_name().substr(0, 64);
            const auto lent_to = [&] {
                std::string by = "?";
                for (const ext::Down& m : y.got)
                    if (const auto* l = std::get_if<ext::Lent>(&m)) by = l->list.empty() ? std::string{"-"} : l->list.front().by;
                return by;
            };
            const bool named = echo && until(step, {&w, &y}, [&] { return lent_to() == me; }, 3000);
            ok(named, "keep/places: ...the windows there are told which computer shows it now");
            if (!named) std::printf("    (lent to \"%s\", this is \"%s\")\n", lent_to().c_str(), me.c_str());
        }
        // dev's window takes it back by asking (its card's enter): nothing holds it but a relay, so at once
        auto b = t ? kept::attach(t->tab, 80, 24, kept::kNothing, kept::Want{.address = raddr, .ask = true}, &why) : std::nullopt;
        std::string home;
        if (b) {
            p.emplace(b->pty);
            // its screen: the keeper's (read at the size the window here had, then made this window's), and what came after
            home = pack_text(b->pack, 80, 24) + p->prelude();
        }
        ok(b && home.find("from-here") != std::string::npos && until(step, {&w, &y}, [&] { return open().size() == 1 && open().front().by.empty(); }, 5000),
           "keep/places: the window there takes it back: what was typed here is on its screen, and here it is listed as open in a window there again");
        if (!b) std::printf("    (%s)\n", why.c_str());
        if (b) {   // who asks, as dev's window hears it -- and a window that keeps its tab is said to have kept it
            const auto last_by = [&] {
                std::string by = "?";
                for (const ext::Down& m : y.got)
                    if (const auto* yl = std::get_if<ext::Yield>(&m)) by = yl->by;
                return by;
            };
            const auto asks = [&](std::vector<std::string> caps, bool wait_no) {
                y.got.clear();
                Win a = hello(raddr, std::move(caps));
                a.send(ext::Take{.tab = static_cast<std::uint64_t>(t->tab)});
                a.send(thp::Attach{.tab = thp::TabId{t->tab}, .cols = 80, .rows = 24, .formats = {"vt"}});
                std::pair<std::string, std::string> said{"?", ""};
                if (until(step, {&a, &y}, [&] { return last_by() != "?"; }, 3000)) said.first = last_by();
                if (wait_no && until(step, {&a, &y}, [&] { return a.last<thp::Error>() != nullptr; }, 6000)) said.second = a.last<thp::Error>()->text;
                a.send(thp::Bye{});
                (void)until(step, {&a, &y}, [] { return false; }, 50);
                return said;
            };
            const auto near = asks({"handoff"}, true);          // a window of dev's own: the tab would move, nobody is named
            const auto far = asks({"window=1048576"}, false);   // a keeper elsewhere that does not say its name
            ok(near.first.empty() && far.first == "another computer",
               "keep/places: a window of the same computer asks with no name (the tab moves); a nameless keeper elsewhere is still another computer");
            ok(near.second.find("did not let go") != std::string::npos, "keep/places: ...a window that keeps its tab: the one that asked is told so, in words");
            if (near.second.find("did not let go") == std::string::npos) std::printf("    (by \"%s\" / \"%s\", said \"%s\")\n", near.first.c_str(), far.first.c_str(), near.second.c_str());
        }
        if (p) p->end();
        p.reset();
        w.send(ext::Leave{.name = "dev6"});
        w.send(thp::Bye{});
        (void)until(step, {&w, &y}, [] { return false; }, 200);
    }

    // ── the size a tab is drawn for: dev's keeper from an older hand, its screen made at its own window's size ──
    {
        const std::string faddr = address("dev8"), laddr = address("here8");
        ipc::Listener lis = ipc::Listener::listen(faddr);
        struct Peer {
            ipc::Conn conn;
            thp::Decoder<ext::Up> in;
        };
        std::vector<std::unique_ptr<Peer>> peers;
        Peer* far = nullptr;
        std::vector<thp::Attach> attaches;
        std::vector<thp::Size> sizes;
        bool knows_sizes = false;
        // its tab's screen as a window there (120x30) left it: lines, a mark far to the right, the cursor behind it
        std::string drawn;
        for (int i = 1; i <= 40; ++i) drawn += "row " + std::to_string(i) + "\r\n";
        drawn += "\x1b[25;100Hmark@";
        toe::term::Model there{toe::term::Config{}, toe::Extent{120, 30}};
        (void)toe::term::feed_output(there, drawn);
        const auto say = [&](Peer& to) {
            std::vector<std::string> caps{"x-hand-gen=1", "instance=dev8"};
            // (an older hand: THP version 1. One that knows what size each byte was drawn for: version 2)
            (void)to.conn.send(thp::encode(thp::Hello{.version = knows_sizes ? std::uint16_t{2} : std::uint16_t{1}, .who = "hand (dev8)", .caps = std::move(caps)}) +
                               thp::encode(thp::Tabs{.list = {thp::TabInfo{.id = 5, .title = "work", .cols = 120, .rows = 30}}}));
        };
        Keeper here{Options{.address = laddr, .ring = 64u << 10, .linger_ms = -1}};
        const Step step = [&] {
            (void)here.step(1);
            while (auto c = lis.accept()) peers.push_back(std::make_unique<Peer>(Peer{std::move(*c), {}}));
            for (auto& p : peers) {
                std::string buf;
                if (p->conn.read(buf) > 0) p->in.feed(buf);
                while (auto m = p->in.next())
                    if (const auto* h = std::get_if<thp::Hello>(&*m)) {
                        if (h->cap("window")) far = p.get();
                        say(*p);
                    } else if (const auto* a = std::get_if<thp::Attach>(&*m)) {
                        // as an older hand answers: the screen at the size its own window had, whatever is asked
                        attaches.push_back(*a);
                        thp::Snapshot s{.tab = a->tab, .at = 1000, .format = "vt", .cols = 120, .rows = 30};
                        s.data.data = toe::term::vt_snapshot(there);
                        (void)p->conn.send(thp::encode(thp::Took{.tab = a->tab, .upto = 0}) + thp::encode(s));
                    } else if (const auto* z = std::get_if<thp::Size>(&*m)) {
                        sizes.push_back(*z);
                    }
                (void)p->conn.flush();
            }
        };
        Win w = hello(laddr);
        w.send(ext::Reach{.name = "dev8", .argv = stdio_to(faddr)});
        const bool up = lis.ok() && until(step, {&w}, [&] { return !w.tabs_at("dev8").empty(); }, 10000);
        const thp::TabId lt = up ? thp::TabId{w.tabs_at("dev8").front().id} : thp::TabId::none;
        // a window here, 50x20, asks for it as hand's does: take, then attach
        w.send(ext::Take{.tab = static_cast<std::uint64_t>(lt)});
        w.send(thp::Attach{.tab = lt, .cols = 50, .rows = 20, .formats = {"vt"}});
        const bool came = up && until(step, {&w}, [&] { return !w.seen(lt).empty() && sizes.size() >= 2; }, 8000);
        ok(came && sizes.back().cols == 50 && sizes.back().rows == 20,
           "keep/places: the size of the window here is said again once dev grants the tab (an older hand does not hear one said while the attach waits)");
        if (!came) std::printf("    (up %d, %zu attaches, %zu sizes, %zu bytes here)\n", up ? 1 : 0, attaches.size(), sizes.size(), w.seen(lt).size());
        (void)until(step, {&w}, [] { return false; }, 100);
        toe::term::Model truth{toe::term::Config{}, toe::Extent{120, 30}};
        (void)toe::term::feed_output(truth, drawn);
        toe::term::resize(truth, toe::Extent{50, 20});
        toe::term::Model got{toe::term::Config{}, toe::Extent{50, 20}};
        (void)toe::term::feed_output(got, w.seen(lt));
        const bool as_is_differs = text_of(toe::term::vt_snapshot(there), 50, 20) != text_of(truth);   // (what the window got before: dev's bytes as they came)
        const bool same = came && text_of(got) == text_of(truth) && got.screen.cursor().row.get() == truth.screen.cursor().row.get() &&
                          got.screen.cursor().col.get() == truth.screen.cursor().col.get();
        ok(same && as_is_differs, "keep/places: a screen dev made at 120x30 reaches a 50x20 window here as a resize would leave it: its lines, its history, its cursor");
        if (!same || !as_is_differs)
            std::printf("    (as it came differs %d; cursor %d,%d want %d,%d)\n--- got\n%s--- want\n%s", as_is_differs ? 1 : 0, got.screen.cursor().row.get(),
                        got.screen.cursor().col.get(), truth.screen.cursor().row.get(), truth.screen.cursor().col.get(), text_of(got).c_str(), text_of(truth).c_str());
        // another machine's window takes it there, then the window here types: asked for whole -- what dev
        // printed meanwhile was drawn for that window, and an older hand would send it from where we were
        const auto taken_there = [&] {
            if (far != nullptr) (void)far->conn.send(thp::encode(thp::Error{.tab = thp::TabId{5}, .code = 5, .text = "taken by another window"}));
            return until(step, {&w}, [&] { return w.place("dev8") && !w.place("dev8")->elsewhere.empty(); }, 3000);
        };
        const auto typed = [&](const char* key) {
            const std::size_t n = attaches.size();
            w.send(thp::In{.tab = lt, .data = {key}});
            return until(step, {&w}, [&] { return attaches.size() > n; }, 5000);
        };
        const bool whole = came && taken_there() && typed("x") && attaches.back().have == thp::kNothing && attaches.back().cols == 50;
        ok(whole, "keep/places: taken by a window elsewhere and asked back: an older hand there is asked for its screen, not for the bytes since (drawn for that window)");
        // ...a keeper there that knows what size each byte was drawn for is asked from where we are: it decides
        knows_sizes = true;
        if (far != nullptr) say(*far);
        (void)until(step, {&w}, [] { return false; }, 100);
        const bool from = whole && taken_there() && typed("y") && attaches.back().have == 1000;
        ok(from, "keep/places: ...one that knows the size each byte was drawn for (THP version 2) is asked from where we are, and decides");
        if (!whole || !from) std::printf("    (%zu attaches, the last from %llu at %ux%u)\n", attaches.size(),
                                         attaches.empty() ? 0ull : static_cast<unsigned long long>(attaches.back().have),
                                         attaches.empty() ? 0u : attaches.back().cols, attaches.empty() ? 0u : attaches.back().rows);
        w.send(ext::Leave{.name = "dev8"});
        w.send(thp::Bye{});
        (void)until(step, {&w}, [] { return false; }, 100);
    }

    // ── a link older than the binaries at its ends: what each can do is what it says now ──
    {
        // dev's keeper as it was when the link came up (an older hand: no x-hand-yield), spoken by hand here
        const std::string faddr = address("dev7"), laddr = address("here7");
        ipc::Listener lis = ipc::Listener::listen(faddr);
        struct Peer {
            ipc::Conn conn;
            thp::Decoder<ext::Up> in;
        };
        std::vector<std::unique_ptr<Peer>> peers;   // the bridge's look first (is a keeper there?), then the link
        Peer* far = nullptr;                        // the one a relay greeted
        int hellos = 0;
        std::string named;
        bool reads_lent = false;
        std::string gen = "1";
        bool can_yield = false;
        int looks = 0;
        const auto say = [&](Peer& to) {
            std::vector<std::string> caps{"x-hand-gen=" + gen, "instance=dev7"};
            if (can_yield) caps.emplace_back(ext::kYieldCap);
            if (can_yield) caps.emplace_back(ext::kPeekCap);
            (void)to.conn.send(thp::encode(thp::Hello{.who = "hand (dev7)", .caps = std::move(caps)}) +
                               thp::encode(thp::Tabs{.list = {thp::TabInfo{.id = 5, .title = "work", .cols = 80, .rows = 24, .state = thp::TabInfo::State::shown}}}));
        };
        const Step step = [&] {
            while (auto c = lis.accept()) peers.push_back(std::make_unique<Peer>(Peer{std::move(*c), {}}));
            for (auto& p : peers) {
                std::string buf;
                if (p->conn.read(buf) > 0) p->in.feed(buf);
                while (auto m = p->in.next())
                    if (const auto* k = std::get_if<ext::Peek>(&*m)) {
                        // a far keeper gone wrong: an answer to what was never asked, then one far too big
                        // -- and, the next time, a screen that is not the size it says
                        ++looks;
                        if (looks >= 2) {
                            toe::term::Model big{toe::term::Config{}, toe::Extent{300, 100}};
                            (void)p->conn.send(thp::encode(ext::Peeked{.req = k->req, .tab = k->tab, .state = ext::Peeked::State::screen, .cols = 80, .rows = 24,
                                                                       .data = {toe::term::pack(big)}}));
                            continue;
                        }
                        (void)p->conn.send(thp::encode(ext::Peeked{.req = k->req + 1000, .tab = k->tab, .state = ext::Peeked::State::screen, .cols = 80, .rows = 24, .data = {"junk"}}) +
                                           thp::encode(ext::Peeked{.req = k->req, .tab = k->tab, .state = ext::Peeked::State::screen, .cols = 80, .rows = 24,
                                                                   .data = {std::string(2u << 20, 'x')}}));
                    } else if (const auto* h = std::get_if<thp::Hello>(&*m)) {
                        if (h->cap("window")) {   // a relay's
                            far = p.get();
                            ++hellos;
                            named = h->place;
                            reads_lent = h->cap(ext::kLentCap).has_value();
                        }
                        say(*p);   // as a keeper answers every hello
                    }
                (void)p->conn.flush();
            }
        };
        const bool here_up = lis.ok() && keep::ensure(laddr);
        Win w = hello(laddr);
        w.send(ext::Reach{.name = "dev7", .argv = stdio_to(faddr)});
        const auto pl = [&] { return w.place("dev7").value_or(ext::PlaceInfo{}); };
        const bool stuck = here_up && until(step, {&w}, [&] { return pl().state == S::up && pl().elsewhere.size() == 1; }, 10000);
        ok(stuck && pl().open.empty() && hellos == 1,
           "keep/places: dev's keeper from an older hand: its window's tab is known here, and not to be asked for");
        const std::uint64_t far_tab = w.tabs_at("dev7").empty() ? 0 : w.tabs_at("dev7").front().id;
        w.send(ext::Peek{.req = 1, .tab = far_tab});
        const bool old_no = until(step, {&w}, [&] { return peeked(w, 1) != nullptr; }, 5000);
        ok(old_no && peeked(w, 1)->state == ext::Peeked::State::none && peeked(w, 1)->why.find("older") != std::string::npos && looks == 0,
           "keep/peek: a keeper there too old to show a preview is not asked: the window hears why at once");
        // dev's keeper is replaced in place by one that can be asked: it says hello again, on the same link
        gen = "2";
        can_yield = true;
        if (far != nullptr) say(*far);
        const bool offered = stuck && until(step, {&w}, [&] { return pl().open.size() == 1 && hellos == 2; }, 5000);
        ok(offered && pl().open.front().title == "work" && !named.empty() && reads_lent,
           "keep/places: ...upgraded in place there, on the same link: the tab can be brought now, and dev hears what this keeper reads");
        (void)until(step, {&w}, [] { return false; }, 150);
        ok(hellos == 2, "keep/places: ...its answer to that is not answered again");
        w.send(ext::Peek{.req = 2, .tab = far_tab});
        const bool bad_no = until(step, {&w}, [&] { return peeked(w, 2) != nullptr; }, 5000);
        (void)until(step, {&w}, [] { return false; }, 100);
        ok(bad_no && looks == 1 && peeked(w, 2)->state == ext::Peeked::State::none && peeked(w, 2)->data.data.empty() &&
               std::ranges::count_if(w.got, [](const ext::Down& m) { return std::holds_alternative<ext::Peeked>(m); }) == 2,
           "keep/peek: a keeper there that answers what was never asked, then with 2 MB: the first is dropped, the second refused, nothing of either reaches the window");
        w.send(ext::Peek{.req = 3, .tab = far_tab});
        const bool lie_no = until(step, {&w}, [&] { return peeked(w, 3) != nullptr; }, 5000);
        ok(lie_no && looks == 2 && peeked(w, 3)->state == ext::Peeked::State::none && peeked(w, 3)->data.data.empty(),
           "keep/peek: ...and a screen that says 80x24 and is packed at 300x100 (what a window would size itself to) is refused here");
        // the keeper here is replaced in place: its links hear the new one's hello, dev's and a window's
        const auto heard = [&] { return std::ranges::count_if(w.got, [](const ext::Down& m) { return std::holds_alternative<thp::Hello>(m); }); };
        const auto heard0 = heard();
        std::string why;
        const bool upgraded = offered && keep::request_upgrade(laddr, &why);
        const bool again = upgraded && until(step, {&w}, [&] { return hellos == 3 && heard() == heard0 + 1; }, 5000);
        (void)until(step, {&w}, [] { return false; }, 150);
        ok(again && hellos == 3 && pl().state == S::up && pl().open.size() == 1,
           "keep/places: upgraded in place here: dev and the window hear the new keeper's hello, once, and the tab is still to be brought");
        if (!again) std::printf("    (upgraded %d [%s], hellos %d, heard %d)\n", upgraded ? 1 : 0, why.c_str(), hellos, static_cast<int>(heard() - heard0));
        // ── dev's keeper gone wrong (or not hand at all): what it can make this one hold is bounded ──
        if (far != nullptr && again) {
            const auto work = [&] {
                for (const auto& i : w.tabs_at("dev7"))
                    if (i.id == far_tab) return i;
                return thp::TabInfo{};
            };
            // names a megabyte long, with an escape sequence in them: listed cut, and clean
            std::string huge(1u << 20, 'T');
            huge.insert(3, "\x1b]0;evil\x07\n");
            (void)far->conn.send(thp::encode(thp::Tabs{.list = {thp::TabInfo{.id = 5, .title = huge, .cwd = std::string(1u << 20, '/'), .program = std::string(70000, 'p'),
                                                                             .cols = 80, .rows = 24, .state = thp::TabInfo::State::shown}}}));
            const bool cut = until(step, {&w}, [&] { return work().title.size() == 256; }, 8000);
            const thp::TabInfo listed = work();
            ok(cut && listed.cwd.size() == 4096 && listed.program.size() == 64 &&
                   std::ranges::none_of(listed.title, [](char ch) { return static_cast<unsigned char>(ch) < 0x20; }),
               "keep/hostile: a megabyte of title, folder and program from there, escapes in it: listed here cut (256 / 4096 / 64) and clean");
            if (!cut) std::printf("    (title %zu, cwd %zu, program %zu)\n", listed.title.size(), listed.cwd.size(), listed.program.size());
            // four hundred tabs: 128 are relayed, the rest refused, and the keeper is as it was
            thp::Tabs lots{.list = {thp::TabInfo{.id = 5, .title = "work", .cols = 80, .rows = 24, .state = thp::TabInfo::State::shown}}};
            for (std::uint64_t id = 100; id < 500; ++id) lots.list.push_back(thp::TabInfo{.id = id, .title = "t" + std::to_string(id), .cols = 80, .rows = 24});
            (void)far->conn.send(thp::encode(lots));
            const bool capped = until(step, {&w}, [&] { return w.tabs_at("dev7").size() >= 128; }, 10000);
            (void)until(step, {&w}, [] { return false; }, 300);
            const auto st = keep::status(laddr);
            ok(capped && w.tabs_at("dev7").size() == 128 && st && st->tabs.size() == 128,
               "keep/hostile: four hundred tabs listed there: 128 are relayed here, no more, and this keeper answers as before");
            if (!capped || w.tabs_at("dev7").size() != 128) std::printf("    (%zu relayed)\n", w.tabs_at("dev7").size());
            // a thousand renames in a burst: a listing or two here, not a thousand
            const auto listings = [&] { return std::ranges::count_if(w.got, [](const ext::Down& m) { return std::holds_alternative<thp::Tabs>(m); }); };
            const auto l0 = listings();
            std::string burst;
            for (int i = 0; i < 1000; ++i) burst += thp::encode(thp::Meta{.tab = thp::TabId{5}, .title = "r" + std::to_string(i)});
            (void)far->conn.send(burst);
            const bool renamed = until(step, {&w}, [&] { return work().title == "r999"; }, 8000);
            ok(renamed && listings() - l0 <= 4, "keep/hostile: a thousand renames in a burst from there: its last name is listed, in a listing or two");
            if (!renamed || listings() - l0 > 4) std::printf("    (title '%s', %d listings)\n", work().title.c_str(), static_cast<int>(listings() - l0));
        }
        w.send(ext::Leave{.name = "dev7"});
        w.send(thp::Bye{});
        (void)until(step, {&w}, [] { return false; }, 200);
    }

    // ── one machine under two names: one of them speaks for it, whichever links are up ──
    {
        const std::string raddr = address("twin"), other = raddr + "-b", laddr = address("here9");
        auto dev = std::make_unique<Keeper>(Options{.address = raddr, .place = "twin", .linger_ms = -1});
        Keeper here{Options{.address = laddr, .linger_ms = -1}};
        const Step step = [&] {
            if (dev) (void)dev->step(1);
            (void)here.step(1);
        };
        std::error_code ec;
        std::filesystem::create_symlink(raddr, other, ec);   // (its first name goes by another path to the same keeper: that link can be told from the other's)
        Win w = hello(laddr);
        const auto is = [&](const char* name, S s) { const auto p = w.place(name); return p && p->state == s; };
        const auto reach = [&](const char* name, const std::string& at) {
            w.send(ext::Reach{.name = name, .argv = stdio_to(at)});
            return until(step, {&w}, [&] { return is(name, S::up); }, 10000);
        };
        const bool both = reach("first", other) && reach("second", raddr);
        ok(both && w.place("first")->same.empty() && w.place("second")->same == "first", "keep/places: one machine reached by two names: the second says it is the first");
        if (const auto pids = proc_ids(); both && !pids.empty()) {
            const std::size_t from = w.got.size();
            const pid_t b = bridge_pid(pids, other);
            if (b > 0) mayag::os::signal_child(static_cast<std::uint64_t>(b), mayag::os::child_signal::kill);
            const bool back = b > 0 && until(step, {&w}, [&] { return !is("first", S::up); }, 5000) && until(step, {&w}, [&] { return is("first", S::up); }, 10000);
            int told = 0, turned = 0, wrong = 0;
            for (std::size_t i = from; i < w.got.size(); ++i)
                if (const auto* p = std::get_if<ext::Places>(&w.got[i]); p != nullptr && p->list.size() == 2) {
                    ++told;
                    const auto& a = p->list[0];
                    const auto& z = p->list[1];
                    turned += a.state != S::up && a.same == "second" && z.same.empty() ? 1 : 0;
                    wrong += a.same.empty() == z.same.empty() ? 1 : 0;
                }
            ok(back && turned > 0 && wrong == 0 && w.place("second")->same == "first", "keep/places: ...the first's link drops: the second speaks for it until it is back, never both");
            if (!back || turned == 0 || wrong != 0) std::printf("    (bridge %d back %d; told %d times, %d of them by the second, %d wrong)\n", static_cast<int>(b), back ? 1 : 0, told, turned, wrong);
        }
        // all of its links down
        dev.reset();
        const bool down = both && until(step, {&w}, [&] { return !is("first", S::up) && !is("second", S::up); }, 5000);
        ok(down && w.place("first")->same.empty() && w.place("second")->same == "first", "keep/places: ...and with both links down it is still one machine");
        for (const char* name : {"first", "second"}) w.send(ext::Leave{.name = name});
        (void)until(step, {&w}, [&] { return !w.place("first") && !w.place("second"); }, 3000);
        std::filesystem::remove(other, ec);
    }

    // ── this machine's keeper is too old for places: one beside it keeps them ──
    mayag::scope([&](mayag::Nursery& n) {
        // the old keeper, as one from before places says hello: no x-hand-place
        const std::string oaddr = address("old");
        ipc::Listener lis = ipc::Listener::listen(oaddr);
        const bool listening = lis.ok();
        const auto stop = mayag::CoOwned<mayag::Flag>::make();
        auto old = n.spawn([](ipc::Listener at, mayag::CoOwned<mayag::Flag> enough) {
            std::vector<ipc::Conn> cs;
            while (!enough->up()) {
                while (auto c = at.accept()) {
                    (void)c->send_all(thp::encode(thp::Hello{.who = "hand (before places)"}) + thp::encode(thp::Tabs{}));
                    cs.push_back(std::move(*c));
                }
                mayag::pause_for(std::chrono::milliseconds(1));
            }
        }, std::move(lis), stop);
        std::string why;
        const auto at = kept::places_address(oaddr, &why);
        const std::string next = kept::beside(oaddr);
        ok(listening && at && *at == next && next != oaddr,
           "keep/places: this machine's keeper too old for places: a newer one beside it keeps them (" + (at ? *at : why) + ")");
        const auto ns = keep::status(next);
        ok(ns && ns->does_places && ns->pid != 0, "keep/places: ...started at once, and it does places");
        auto t = kept::open(PtySpec{.cols = 80, .rows = 24, .shell = self_exe(), .args = {"--cat"}}, kept::Want{.address = next});
        const auto rows = kept::list(next);
        ok(t && std::ranges::any_of(rows, [&](const kept::Row& r) { return r.id == t->tab; }),
           "keep/places: ...a tab opened there is listed there (the next window finds it)");
        if (t) {
            Pty p{t->pty};
            p.end();
        }
        const auto by = Clock::now() + std::chrono::seconds(5);
        while (!kept::list(next).empty() && Clock::now() < by) mayag::pause_for(std::chrono::milliseconds(5));
        stop->raise();
        old.join();
    });
#endif
}

}  // namespace hand::cli::checks

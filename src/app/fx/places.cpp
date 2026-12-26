// hand::fx — places: how the machines that keep this window's tabs are
// reached (core/kept_places.cpp does the talking).

#include "fx.hpp"

#include <hand/core/keep.hpp>
#include <hand/core/kept.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>
#include <hand/ssh/hosts.hpp>
#include <hand/ssh/remote.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>

namespace hand::fx {

void watch_places(Sink out, std::stop_token st, std::string address) {
    kept::watch_places(address, [&] { return st.stop_requested(); },
                       [&](std::vector<kept::PlaceNow> list) { (void)out.send(App::PlaceNews{std::move(list)}); },
                       [&](kept::Question q) { (void)out.send(App::PlaceAsks{std::move(q)}); },
                       [&](const std::string& at, std::vector<kept::Row> rows) { (void)out.send(App::KeptNews{at, std::move(rows)}); });
}

void watch_wanted(Sink out, std::stop_token st, std::string address) {
    const plat::Waker stop;   // asleep until the keeper speaks or this ends: an idle window wakes for nothing
    const std::stop_callback wake(st, [&stop] { stop.signal(); });
    kept::watch_wanted(
        address,
        [&](std::intptr_t h, int ms) {
            if (!st.stop_requested()) (void)plat::wait_readable(stop, h, ms);
            return !st.stop_requested();
        },
        [&](std::uint64_t tab, std::string by) { (void)out.send(App::TabWanted{address, tab, std::move(by)}); },
        [&](std::uint64_t tab) { (void)out.send(App::TabGone{address, tab}); },
        [&](std::vector<kept::PlaceNow::Open> tabs) { (void)out.send(App::LentNews{address, std::move(tabs)}); });
}

void watch_look(Sink out, std::stop_token st, std::string address, std::uint64_t tab) {
    const plat::Waker stop;
    const std::stop_callback wake(st, [&stop] { stop.signal(); });
    kept::watch_peek(
        address, tab,
        [&](std::intptr_t h, int ms) {
            if (!st.stop_requested()) (void)plat::wait_readable(stop, h, ms);
            return !st.stop_requested();
        },
        [&](kept::Look l) {
            (void)out.send(App::TabLook{.address = address, .tab = tab, .cols = l.cols, .rows = l.rows, .pack = std::move(l.pack), .why = std::move(l.why)});
        });
}

void watch_glances(Sink out, std::stop_token st, std::string address) {
    const plat::Waker stop;
    const std::stop_callback wake(st, [&stop] { stop.signal(); });
    kept::watch_glances(
        address,
        [&](std::intptr_t h, int ms) {
            if (!st.stop_requested()) (void)plat::wait_readable(stop, h, ms);
            return !st.stop_requested();
        },
        [&](std::uint64_t tab, kept::Look l) {
            App::TabGlance g{.address = address, .tab = tab, .at = l.at};
            // its screen in words, read here: off the window's thread, and whatever is wrong
            // with another machine's bytes costs this glance, nothing else
            constexpr int kWide = 1000, kTall = 400;
            if (!l.pack.empty() && l.cols >= 2 && l.rows >= 1 && l.cols <= kWide && l.rows <= kTall && Term::pack_size(l.pack) == std::pair{l.cols, l.rows}) {
                try {
                    Term t(l.cols, l.rows, Palette{}, 0);
                    if (t.unpack(l.pack)) {
                        g.full = t.alt_screen();
                        for (const auto& line : t.snapshot().lines) {
                            std::string s;
                            for (const auto& c : line.cells) s += c.text;
                            while (!s.empty() && s.back() == ' ') s.pop_back();
                            g.text += s;
                            g.text += '\n';
                        }
                        while (!g.text.empty() && g.text.back() == '\n') g.text.pop_back();
                    }
                } catch (const std::exception&) {
                    g.text.clear();
                }
            }
            (void)out.send(std::move(g));
        });
}

void retry_place(Sink /*out*/, std::string address, std::string place) { (void)kept::retry_place(address, place); }
void take_back(Sink /*out*/, std::string address, std::uint64_t tab) { (void)kept::take_back(address, tab); }
void end_tab(Sink /*out*/, std::string address, std::uint64_t tab) { (void)kept::end_tab(address, tab); }
void unlink_place(Sink /*out*/, std::string address, std::vector<std::string> names) {
    for (const std::string& n : names) kept::leave_place(address, n);
}
void answer_question(Sink /*out*/, std::string address, std::uint32_t id, std::string text, bool cancel) {
    (void)kept::answer(address, id, text, cancel);
    std::ranges::fill(text, '\0');   // a password: not left lying in freed memory
}

void install_hand(Sink out, Host h, HostBook book) {
    App::HandInstalled done{.alias = h.alias};
    const auto trim = [](std::string s) {
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
        return s;
    };
    std::vector<std::string> base{"ssh", "-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=15"};
    ssh_destination(h, book, base);
    const auto there = [&](const std::string& cmd, std::string_view in = {}) {
        std::vector<std::string> a = base;
        a.push_back(cmd);
        return proc::run(a, in, 180000);
    };
    const proc::Result here = proc::run({"uname", "-sm"}, {}, 5000);
    const proc::Result far = there("uname -sm");
    if (!far.started || far.code != 0) {
        done.what = "it could not be reached without a password (" + trim(far.err.empty() ? far.out : far.err) + ")";
    } else if (trim(far.out) != trim(here.out)) {
        done.what = h.alias + " is " + trim(far.out) + "; this hand is built for " + trim(here.out);
    } else {
        std::ifstream f(self_exe(), std::ios::binary);
        const std::string bin{std::istreambuf_iterator<char>{f}, std::istreambuf_iterator<char>{}};
        // next to it first, then in place in one step: a keeper running the
        // old one there upgrades itself when the file changes
        const proc::Result put =
            bin.empty() ? proc::Result{}
                        // (through sh: the login shell there may read none of this -- fish before 3, nushell)
                        : there("sh -c 'mkdir -p ~/.local/bin && cat > ~/.local/bin/.hand.new && chmod +x ~/.local/bin/.hand.new && "
                                "mv -f ~/.local/bin/.hand.new ~/.local/bin/hand && ~/.local/bin/hand --version'",
                                bin);
        done.ok = put.started && put.code == 0;
        done.what = done.ok ? trim(put.out) : "it did not take (" + trim(put.err.empty() ? put.out : put.err) + ")";
    }
    out.send(std::move(done));
}

void link_place(Sink out, Host h, HostBook book, std::string keep_address) {
    App::PlaceLinked done{.alias = h.alias};
    std::vector<std::string> dest;
    ssh_destination(h, book, dest);
    // this machine's keeper, or the newer one beside it when it is too old
    const std::optional<std::string> keeper = kept::places_address(keep_address, &done.why);
    if (!dest.empty() && keeper) {
        const std::string to = dest.back();
        dest.pop_back();
        const auto fast = remote::latency_opts(book);
        dest.insert(dest.end(), fast.begin(), fast.end());
        const auto bulk = remote::bulk_opts(book);
        dest.insert(dest.end(), bulk.begin(), bulk.end());
        done.ok = kept::reach(h.alias, keep::ssh_recipe(to, dest), kept::Want{.address = *keeper}, &done.why);
    }
    if (!done.ok && done.why.empty()) done.why = "it could not be reached";
    out.send(std::move(done));
}

}  // namespace hand::fx

// hand::fx — ssh: a host's link, and the ports its tunnels hold.

#include "fx.hpp"

#include <hand/ssh/remote.hpp>

#include <chrono>

namespace hand::fx {

App::LinkProbed probe_link_now(const Host& h, const HostBook& book) {
    // Bring the shared connection up (a no-op when it is), then time one
    // request over the kept-open channel: the round trip every keystroke in
    // a tab there costs. A host that refuses says why, in ssh's own terms.
    App::LinkProbed r{.alias = h.alias};
    if (const std::string why = remote::warm(h, book); !why.empty()) {
        r.error = why;
        return r;
    }
    (void)remote::exec(h, book, "true", {}, 10000);   // the channel itself, outside the timing
    const auto t0 = proc::Clock::now();
    const auto x = remote::exec(h, book, "true", {}, 10000);
    if (x.started && x.code == 0) {
        r.up = true;
        r.rtt_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(proc::Clock::now() - t0).count());
    } else {
        r.error = x.timed_out ? "timed out" : remote::explain(x.err, x.code);
    }
    return r;
}

void probe_link(Sink out, Host h, HostBook book) { out.send(App::Msg{probe_link_now(h, book)}); }

void tunnel_scan(Sink out) {
    bool known = true;
    App::TunnelScan s;
    for (const auto& l : proc::tcp_listeners(&known)) { s.ports.push_back(l.port); s.owners.push_back(l.process); }
    s.known = known;
    out.send(App::Msg{std::move(s)});
}

}  // namespace hand::fx

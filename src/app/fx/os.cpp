// hand::fx — the desktop around hand: links and notifications.

#include "fx.hpp"

#include <hand/core/appearance.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>

namespace hand::fx {

void notify(proc::DesktopNote n) { (void)proc::notify(n); }
void open_url(std::string launcher, std::string url) {
    // A launcher named in hand.vibe wins. "xdg-open" (the old default, in
    // many saved files) means "the system's opener": on a Mac that is `open`.
    if (launcher.empty() || launcher == "xdg-open") return proc::open_url(url);
    spawn_detached({launcher, url});
}
void new_window(std::string machine) {
    // a machine's name, or chosen tabs: one "address#id" a line (TabsAct window)
    if (machine.find('#') == std::string::npos) return spawn_detached({plat::self_exe(), "--tabs-of", std::move(machine)});
    std::vector<std::string> argv{plat::self_exe()};
    for (std::size_t at = 0; at < machine.size();) {
        const std::size_t nl = std::min(machine.find('\n', at), machine.size());
        if (nl > at) {
            argv.emplace_back("--tab");
            argv.push_back(machine.substr(at, nl - at));
        }
        at = nl + 1;
    }
    if (argv.size() > 1) spawn_detached(argv);
}

void watch_desktop(Sink out, std::stop_token st) {
    watch_appearance(st, [&](Appearance a) { (void)out.send(App::Desktop{a}); });
}

}  // namespace hand::fx

// hand::fx — the desktop around hand: links and notifications.

#include "fx.hpp"

#include <hand/core/proc.hpp>

namespace hand::fx {

void open_detached(std::vector<std::string> argv) { spawn_detached(argv); }
void notify(proc::DesktopNote n) { (void)proc::notify(n); }
void open_url(std::string launcher, std::string url) {
    // A launcher named in hand.vibe wins. "xdg-open" (the old default, in
    // many saved files) means "the system's opener": on a Mac that is `open`.
    if (launcher.empty() || launcher == "xdg-open") return proc::open_url(url);
    spawn_detached({launcher, url});
}

}  // namespace hand::fx

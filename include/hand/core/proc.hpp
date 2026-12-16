#pragma once
// hand::proc — the desktop around the terminal, behind one small seam.
//
//   open_url(url)         a link, in the system's opener
//   notify(note)          a desktop notification
//   host_name()           this machine, as OSC 7 names it
//
// POSIX in proc_posix.cpp, Windows in proc_win.cpp; nothing above this
// header includes an OS header.

#include <string>

namespace hand::proc {

/// Open a link with the system's opener (`open` on macOS, xdg-open on the
/// free desktops, the shell's association on Windows). Detached: never waits
/// for the browser it starts.
void open_url(const std::string& url);
/// A desktop notification. `tag`: a later one with the same tag replaces it
/// (where the notification daemon honours that); `urgency` 0 low, 1 normal,
/// 2 critical; `expire_ms` -1 the daemon's policy, 0 never. notify-send on
/// the free desktops, osascript on macOS; detached. False where there is no
/// way (Windows, for now): the caller shows its own.
struct DesktopNote {
    std::string title, body, tag;
    int urgency = 1;
    int expire_ms = -1;
};
bool notify(const DesktopNote& n);
/// This machine's name, as a shell would report it in OSC 7.
[[nodiscard]] std::string host_name();

}  // namespace hand::proc

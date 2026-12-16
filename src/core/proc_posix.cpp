// hand::proc — POSIX (Linux, macOS).

#include <mayag/core/target.hpp>
#include <hand/core/proc.hpp>
#include <hand/core/pty.hpp>

#if !MAYAG_OS_WINDOWS

#include <string>
#include <vector>

#include <unistd.h>   // gethostname

namespace hand::proc {

void open_url(const std::string& url) {
#if MAYAG_OS_APPLE
    spawn_detached({"open", url});
#else
    spawn_detached({"xdg-open", url});
#endif
}

bool notify(const DesktopNote& n) {
#if MAYAG_OS_APPLE
    // AppleScript string literals: backslash and quote escaped
    const auto quote = [](const std::string& s) {
        std::string q = "\"";
        for (const char c : s) {
            if (c == '\\' || c == '"') q += '\\';
            q += c;
        }
        return q + '"';
    };
    std::string script = "display notification " + quote(n.body.empty() ? n.title : n.body);
    if (!n.body.empty()) script += " with title " + quote(n.title);
    spawn_detached({"osascript", "-e", script});
#else
    std::vector<std::string> argv{"notify-send", "-a", "hand", "-u", n.urgency <= 0 ? "low" : n.urgency >= 2 ? "critical" : "normal"};
    if (n.expire_ms >= 0) { argv.push_back("-t"); argv.push_back(std::to_string(n.expire_ms)); }
    if (!n.tag.empty()) {   // replace the earlier one: the two hints daemons know (dunst, mako, notify-osd...)
        argv.push_back("-h"); argv.push_back("string:x-canonical-private-synchronous:hand-" + n.tag);
        argv.push_back("-h"); argv.push_back("string:x-dunst-stack-tag:hand-" + n.tag);
    }
    argv.push_back("--");
    argv.push_back(n.title);
    if (!n.body.empty()) argv.push_back(n.body);
    spawn_detached(argv);
#endif
    return true;
}

std::string host_name() {
    char b[256] = {};
    if (::gethostname(b, sizeof b - 1) != 0) return {};
    return b;
}

}  // namespace hand::proc

#endif  // !_WIN32

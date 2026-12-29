// hand::proc — POSIX (Linux, macOS).

#include <mayag/core/target.hpp>
#include <hand/core/proc.hpp>
#include <hand/core/pty.hpp>

#if !MAYAG_OS_WINDOWS

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <unistd.h>

#if MAYAG_OS_APPLE
#  include <arpa/inet.h>   // ntohs
#  include <libproc.h>     // proc_listpids, proc_pidinfo, proc_pidfdinfo, proc_name
#  include <sys/proc_info.h>
#endif

namespace hand::proc {

std::vector<Listener> tcp_listeners(bool* ok) {
    std::vector<Listener> out;
    const auto add = [&](int port, int pid, std::string name) {
        for (const auto& l : out) if (l.port == port) return;
        out.push_back({port, pid, std::move(name)});
    };
#if MAYAG_OS_LINUX
    if (ok) *ok = true;
    for (const char* f : {"/proc/net/tcp", "/proc/net/tcp6"}) {
        std::ifstream in{f};
        std::string line;
        std::getline(in, line);   // header
        while (std::getline(in, line)) {
            std::istringstream ss{line};
            std::string sl, local, remote, st;
            ss >> sl >> local >> remote >> st;
            if (st != "0A") continue;   // LISTEN
            const auto c = local.rfind(':');
            if (c == std::string::npos) continue;
            add(static_cast<int>(std::strtol(local.c_str() + c + 1, nullptr, 16)), 0, "");
        }
    }
#elif MAYAG_OS_APPLE
    // No /proc: walk every process's sockets with libproc (what lsof does,
    // in-process). Only processes of this user answer, which is exactly the
    // set that matters -- the tunnels are this user's ssh.
    if (ok) *ok = true;
    std::vector<pid_t> pids(4096);
    int n = ::proc_listpids(PROC_ALL_PIDS, 0, pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    if (n <= 0) { if (ok) *ok = false; return out; }
    pids.resize(static_cast<std::size_t>(n) / sizeof(pid_t));
    std::vector<proc_fdinfo> fds;
    for (const pid_t pid : pids) {
        if (pid <= 0) continue;
        const int bytes = ::proc_pidinfo(pid, PROC_PIDLISTFDS, 0, nullptr, 0);
        if (bytes <= 0) continue;
        fds.resize(static_cast<std::size_t>(bytes) / sizeof(proc_fdinfo) + 16);
        const int got = ::proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds.data(), static_cast<int>(fds.size() * sizeof(proc_fdinfo)));
        if (got <= 0) continue;
        std::string name;
        for (std::size_t i = 0; i < static_cast<std::size_t>(got) / sizeof(proc_fdinfo); ++i) {
            if (fds[i].proc_fdtype != PROX_FDTYPE_SOCKET) continue;
            socket_fdinfo si{};
            if (::proc_pidfdinfo(pid, fds[i].proc_fd, PROC_PIDFDSOCKETINFO, &si, sizeof si) != sizeof si) continue;
            if (si.psi.soi_kind != SOCKINFO_TCP || si.psi.soi_proto.pri_tcp.tcpsi_state != TSI_S_LISTEN) continue;
            if (name.empty()) {
                char b[2 * MAXCOMLEN + 1] = {};
                if (::proc_name(pid, b, sizeof b) > 0) name = b;
            }
            add(static_cast<int>(ntohs(static_cast<std::uint16_t>(si.psi.soi_proto.pri_tcp.tcpsi_ini.insi_lport))),
                static_cast<int>(pid), name);
        }
    }
#else
    if (ok) *ok = false;
#endif
    return out;
}

std::vector<RawSession> putty_sessions(const std::string& root) {
    std::vector<RawSession> out;
    std::string dir = root;
    if (dir.empty()) {
        const char* h = std::getenv("HOME");
        if (!h) return out;
        dir = std::string{h} + "/.putty/sessions";
    }
    std::error_code ec;
    for (const auto& f : std::filesystem::directory_iterator{dir, ec}) {
        RawSession rs;
        const std::string enc = f.path().filename().string();
        for (std::size_t k = 0; k < enc.size(); ++k) {
            if (enc[k] == '%' && k + 2 < enc.size()) { rs.name += static_cast<char>(std::strtol(enc.substr(k + 1, 2).c_str(), nullptr, 16)); k += 2; }
            else rs.name += enc[k];
        }
        std::ifstream in{f.path()};
        std::string line;
        while (std::getline(in, line)) {
            const auto eq = line.find('=');
            if (eq != std::string::npos) rs.values[line.substr(0, eq)] = line.substr(eq + 1);
        }
        out.push_back(std::move(rs));
    }
    return out;
}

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

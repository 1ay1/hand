// hand::cli — hand as its own test fixture: tiny programs the self-test runs
// on a pty, so a UI test never depends on coreutils or on a shell.
//
//   hand --emit-red   print red text and exit 7 (colour through a ConPTY)
//   hand --cat-v      raw mode + mouse reporting, echo input in caret notation
//   hand --cat        `cat`: copy stdin to stdout (the tty echoes each key) -- the echo_latency program
//   hand --yes        `yes`: "y" lines as fast as the pty takes them -- the flood
//   hand --lines N    "line 1".."line N", then --cat: a tab that printed and stays (the keeper's checks)
//   hand --fake-ssh A ssh with no network: asks a password via SSH_ASKPASS, then is `hand keep --stdio` to A
//
// --cat and --yes make the perf gates one program on every OS: Windows has no
// coreutils, so they used to be skipped there, and its pty path went unmeasured.

#include <mayag/core/sync.hpp>
#include <mayag/core/target.hpp>
#include <hand/core/platform.hpp>
#include "cli.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#if MAYAG_OS_WINDOWS
#  include <windows.h>   // --cat-v puts the console in raw mode
#else
#  include <csignal>
#  include <poll.h>
#  include <termios.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

namespace hand::cli {

using namespace mayag;

std::optional<int> fixture(int argc, char** argv) {
#if !MAYAG_OS_WINDOWS
    // ── --fake-ssh ADDR: ssh as the keeper sees it, with no network ────────
    // Asks for a password through $SSH_ASKPASS exactly as ssh does (the
    // prompt as its argument, the answer on its stdout); "sesame" lets you
    // in -- to the keeper at ADDR, as `hand keep --stdio` -- anything else
    // is refused the way ssh refuses (stderr, exit 255).
    if (argc >= 3 && std::string_view{argv[1]} == "--fake-ssh") {
        const char* ask = std::getenv("SSH_ASKPASS");
        std::string answer;
        if (ask != nullptr) {
            int fds[2];
            if (::pipe(fds) == 0) {
                const pid_t pid = ::fork();
                if (pid == 0) {
                    ::dup2(fds[1], 1);
                    ::close(fds[0]);
                    ::execl(ask, ask, "dev's password: ", static_cast<char*>(nullptr));
                    ::_exit(127);
                }
                ::close(fds[1]);
                char buf[256];
                ssize_t n = 0;
                while ((n = ::read(fds[0], buf, sizeof buf)) > 0) answer.append(buf, static_cast<std::size_t>(n));
                ::close(fds[0]);
                int status = 0;
                (void)::waitpid(pid, &status, 0);
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) answer.clear();
            }
        }
        while (!answer.empty() && (answer.back() == '\n' || answer.back() == '\r')) answer.pop_back();
        if (answer != "sesame") {
            std::fputs("dev: Permission denied (password).\n", stderr);
            return 255;
        }
        const std::string self = plat::self_exe();
        ::execl(self.c_str(), self.c_str(), "keep", "--stdio", "--address", argv[2], static_cast<char*>(nullptr));
        return 127;
    }
    // ── --slow-link RATE HELD ADDR [DELAY]: the keeper at ADDR over a slow network ───
    // `hand keep --stdio --address ADDR`, its answers passed on at RATE bytes
    // a second, with up to HELD bytes of them taken ahead and waiting in the
    // way (what a TCP send buffer and ssh's channel window hold on a real
    // link: whatever is in there is in front of the next byte, whose ever it
    // is). What we are sent goes to it as it comes. DELAY: milliseconds every
    // byte takes on top, each way (a link that is far as well). EVERY STILL:
    // after EVERY bytes it has carried to us it carries nothing for STILL
    // milliseconds (a lost packet: the one stream waits for it to be sent
    // again, whatever is behind it). A link that carries little loses little:
    // the count leaks a tenth of EVERY a second, so only a flood gets there.
    if (argc >= 5 && std::string_view{argv[1]} == "--slow-link") {
        const double rate = std::strtod(argv[2], nullptr);
        const std::size_t held = static_cast<std::size_t>(std::strtoull(argv[3], nullptr, 10));
        const auto delay = std::chrono::milliseconds(argc >= 6 ? std::atoi(argv[5]) : 0);
        const double every = argc >= 8 ? std::strtod(argv[6], nullptr) : 0.0;
        const auto still = std::chrono::milliseconds(argc >= 8 ? std::atoi(argv[7]) : 0);
        double carried = 0.0;
        std::chrono::steady_clock::time_point still_until{};
        int to[2], from[2];
        if (::pipe(to) != 0 || ::pipe(from) != 0) return 127;
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::dup2(to[0], 0);
            ::dup2(from[1], 1);
            for (const int fd : {to[0], to[1], from[0], from[1]}) ::close(fd);
            const std::string self = plat::self_exe();
            ::execl(self.c_str(), self.c_str(), "keep", "--stdio", "--address", argv[4], static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ::close(to[0]);
        ::close(from[1]);
        std::signal(SIGPIPE, SIG_IGN);
        std::string in_net, up;   // its answers on their way; ours on theirs
        std::size_t at = 0;
        using Late = std::deque<std::pair<std::chrono::steady_clock::time_point, std::string>>;
        Late far_down, far_up;    // ...and what has left the slow part, until it is DELAY old
        std::size_t down_at = 0;
        double budget = 0.0;
        auto fed = std::chrono::steady_clock::now();
        std::vector<char> buf(64u << 10);
        bool up_open = true;
        for (;;) {
            const auto now = std::chrono::steady_clock::now();
            const double since = std::chrono::duration<double>(now - fed).count();
            budget = std::min(budget + since * rate, std::max(rate / 50.0, 1500.0));   // (a packet or 20 ms of the link at once)
            carried = std::max(0.0, carried - since * every / 10.0);
            fed = now;
            pollfd p[3] = {{up_open ? 0 : -1, POLLIN, 0}, {in_net.size() - at < held ? from[0] : -1, POLLIN, 0}, {up.empty() ? -1 : to[1], POLLOUT, 0}};
            (void)::poll(p, 3, in_net.size() != at || !far_down.empty() || !far_up.empty() ? 2 : 200);
            // (late from NOW: by `now`, taken before a wait of up to 200 ms on an idle
            // link, the first bytes after a pause were not late at all -- a ping with
            // nothing before it, which is what times the round trip, came back in
            // 40 ms or in none over a link of 40 ms each way)
            const auto came = std::chrono::steady_clock::now();
            if ((p[0].revents & (POLLIN | POLLHUP)) != 0) {
                const ssize_t n = ::read(0, buf.data(), buf.size());
                if (n > 0) far_up.emplace_back(came + delay, std::string{buf.data(), static_cast<std::size_t>(n)});
                else if (n == 0) up_open = false;
            }
            for (const auto t = std::chrono::steady_clock::now(); !far_up.empty() && far_up.front().first <= t; far_up.pop_front()) up += far_up.front().second;
            if (!up.empty()) {
                const ssize_t n = ::write(to[1], up.data(), up.size());
                if (n > 0) up.erase(0, static_cast<std::size_t>(n));
                else if (n < 0 && errno != EAGAIN && errno != EINTR) break;
            }
            if (!up_open && up.empty() && far_up.empty()) break;
            if ((p[1].revents & (POLLIN | POLLHUP)) != 0) {
                const ssize_t n = ::read(from[0], buf.data(), std::min(buf.size(), held - (in_net.size() - at)));
                if (n > 0) in_net.append(buf.data(), static_cast<std::size_t>(n));
                else if (n == 0) break;
            }
            if (const std::size_t go = came < still_until ? 0 : std::min(in_net.size() - at, static_cast<std::size_t>(std::max(budget, 0.0))); go != 0) {
                far_down.emplace_back(came + delay, in_net.substr(at, go));
                at += go;
                budget -= static_cast<double>(go);
                if (carried += static_cast<double>(go); every > 0.0 && carried >= every) {
                    carried = 0.0;
                    still_until = came + still;
                }
                if (at == in_net.size()) { in_net.clear(); at = 0; }
                else if (at >= (64u << 10) && at * 2 >= in_net.size()) { in_net.erase(0, at); at = 0; }
            }
            bool broke = false;
            for (const auto t = std::chrono::steady_clock::now(); !far_down.empty() && far_down.front().first <= t;) {
                const std::string& d = far_down.front().second;
                const ssize_t n = ::write(1, d.data() + down_at, d.size() - down_at);
                if (n < 0 && errno == EINTR) continue;
                if (n < 0) {
                    broke = errno != EAGAIN;
                    break;
                }
                down_at += static_cast<std::size_t>(n);
                if (down_at < d.size()) break;
                far_down.pop_front();
                down_at = 0;
            }
            if (broke) break;
        }
        ::close(to[1]);
        ::close(from[0]);
        (void)::kill(pid, SIGTERM);
        int status = 0;
        (void)::waitpid(pid, &status, 0);
        return 0;
    }
#endif
    // ── --emit-red: the colour-through-the-pty fixture ──────────────────
    // Writing SGR from a program's own stdout is the only reliable way to
    // get colour through a ConPTY: escapes typed on stdin are eaten by the
    // shell's line editor, and conhost re-renders colour from its screen
    // buffer rather than passing the original bytes through. This is the
    // Windows stand-in for `printf '\033[31mred\033[0m'` under /bin/sh.
    if (argc >= 2 && std::string_view{argv[1]} == "--emit-red") {
#if MAYAG_OS_WINDOWS
        const HANDLE hout = ::GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD m = 0;
        ::GetConsoleMode(hout, &m);
        ::SetConsoleMode(hout, m | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#endif
        std::fputs("\x1b[31mred\x1b[0m\r\n", stdout);
        std::fflush(stdout);
        return 7;   // the exit code the test checks for
    }

    // ── --cat-v: hand as its own test fixture ───────────────────────────
    // The mouse tests need a program that puts the tty in raw mode, enables
    // mouse reporting, and echoes every byte it receives in caret notation.
    // That used to be `sh -c 'stty raw -echo; ... exec cat -v'`, which does
    // not exist on Windows -- and even on Linux it made a UI test depend on
    // coreutils. hand is already on the pty, so it plays the part itself.
    if (argc >= 2 && std::string_view{argv[1]} == "--cat-v") {
#if MAYAG_OS_WINDOWS
        // Raw mode: no line buffering, no echo, and crucially no
        // ENABLE_PROCESSED_INPUT, so ctrl-C arrives as a byte, not a signal.
        const HANDLE hin = ::GetStdHandle(STD_INPUT_HANDLE);
        const HANDLE hout = ::GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD in_mode = 0, out_mode = 0;
        ::GetConsoleMode(hin, &in_mode);
        ::GetConsoleMode(hout, &out_mode);
        ::SetConsoleMode(hin, (in_mode & ~static_cast<DWORD>(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT)) |
                                  ENABLE_VIRTUAL_TERMINAL_INPUT);
        ::SetConsoleMode(hout, out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
        termios t{};
        if (::tcgetattr(STDIN_FILENO, &t) == 0) {
            termios raw = t;
            ::cfmakeraw(&raw);
            ::tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        }
#endif
        // Announce readiness and ask for any-motion + SGR mouse reporting,
        // exactly as the old printf did.
        std::fputs("ready\x1b[?1003h\x1b[?1006h\r\n", stdout);
        std::fflush(stdout);

        // Echo in caret notation: ESC as "^[", other controls as "^X".
        for (int c = std::getchar(); c != EOF; c = std::getchar()) {
            const auto u = static_cast<unsigned char>(c);
            if (u == 0x1b) std::fputs("^[", stdout);
            else if (u < 0x20) { std::putchar('^'); std::putchar(static_cast<char>(u + '@')); }
            else if (u == 0x7f) std::fputs("^?", stdout);
            else std::putchar(static_cast<char>(u));
            std::fflush(stdout);   // the test reads this back through a pty
        }
        return 0;
    }

    // ── --cat / --yes: coreutils' two, the same bytes on every OS ───────
    // --stubborn: the program a keeper must not be held hostage by -- it
    // ignores SIGHUP (a hangup does not end it) and never reads its input
    // (what is typed piles up in the tty). Prints "stubborn", then sleeps.
    if (argc >= 2 && std::string_view{argv[1]} == "--stubborn") {
#if !MAYAG_OS_WINDOWS
        std::signal(SIGHUP, SIG_IGN);
#endif
        const std::string_view hi = "stubborn\r\n";
        plat::write_stdout(hi.data(), hi.size());
        for (;;) mayag::pause_for(std::chrono::hours(1));
    }
    // --lines N first prints "line 1" .. "line N" (the keeper's "nobody
    // watching" flood, no shell needed), then is --cat: it stays, so its tab does.
    // --lines N WIDTH: each of them WIDTH wide and in a colour (a build's log,
    // a wide window: the same history is many times the bytes).
    // --lines N WIDTH EVERY: 4 KB of them every EVERY ms (a program that
    // prints steadily, a little at a time).
    const bool lines = argc >= 3 && std::string_view{argv[1]} == "--lines";
    if (lines) {
        const long n = std::strtol(argv[2], nullptr, 10);
        const std::size_t width = argc >= 4 ? static_cast<std::size_t>(std::strtoul(argv[3], nullptr, 10)) : 0;
        const long every = argc >= 5 ? std::strtol(argv[4], nullptr, 10) : 0;
        std::string chunk;
        for (long i = 1; i <= n; ++i) {
            std::string line = "line " + std::to_string(i);
            if (width > line.size()) line = "\x1b[3" + std::to_string(1 + i % 6) + "m" + line + " " + std::string(width - line.size() - 1, '=') + "\x1b[0m";
            chunk += line + "\r\n";
            if (chunk.size() > 4096 || i == n) {
                plat::write_stdout(chunk.data(), chunk.size());
                chunk.clear();
                if (every > 0) mayag::pause_for(std::chrono::milliseconds(every));
            }
        }
    }
    if (lines || (argc >= 2 && std::string_view{argv[1]} == "--cat")) {
        // The terminal's own echo (the tty line discipline; conhost's cooked
        // read) shows each key; the line comes back whole after enter. One
        // OS read per chunk, never stdio's fill-the-buffer fread.
        std::array<char, 4096> b{};
        for (;;) {
            const long n = plat::read_stdin(b.data(), b.size());
            if (n <= 0) break;
            plat::write_stdout(b.data(), static_cast<std::size_t>(n));
        }
        return 0;
    }
    if (argc >= 2 && std::string_view{argv[1]} == "--yes") {
        std::string chunk;   // one big write per call, as GNU yes does
        for (int i = 0; i < 8192; ++i) chunk += "y\n";
        while (plat::write_stdout(chunk.data(), chunk.size())) {}
        return 0;
    }
    return std::nullopt;
}

}  // namespace hand::cli

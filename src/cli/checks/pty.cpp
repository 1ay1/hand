// hand::cli::checks — a real child on a real pty, through toe.

#include <mayag/core/target.hpp>
#include "suites.hpp"

#include <hand/core/platform.hpp>   // self_exe (the Windows branch)
#include <hand/core/proc.hpp>       // tcp_listeners

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace hand::cli::checks {

using namespace mayag;

void pty([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    // a real child on a real pty, through toe (bounded: ≤ 2 s)
    hand::Term t{40, 5, hand::palette_of(hand::reference_config())};
#if MAYAG_OS_WINDOWS
    // Our own binary as the child: it writes the SGR from its
    // own stdout (the one path conhost passes through intact)
    // and exits 7, so this stays a test of the pty and toe
    // rather than of a shell's escape handling.
    const hand::Pty pty{{.cols = 40, .rows = 5, .shell = hand::self_exe(), .args = {"--emit-red"}}};
    const bool up = pty.ok();
    const char* cmd = "";
    const char* what = "ConPTY starts a child on a real pty";
#else
    const hand::Pty pty{{.cols = 40, .rows = 5, .shell = "/bin/sh"}};
    const bool up = pty.ok();
    const char* cmd = "printf '\\033[31mred\\033[0m'; exit 7\n";
    const char* what = "forkpty starts a shell";
#endif
    ok(up, what);
    if (up) {
        pty.write(cmd);
        std::string buf;
        for (int i = 0; i < 40 && hand::pty_read(pty.fd(), buf, 50); ++i) {}
        (void)t.feed(buf);
        bool red = false;
        const auto sg = t.snapshot();
        for (const auto& l : sg.lines)
            for (const auto& c : l.cells) red = red || (c.text == "r" && c.fg == 0xE06C75);
        ok(red, "shell output reaches the grid in the palette's red");
        int code = -1;
        for (int i = 0; i < 40 && code < 0; ++i) { code = hand::pty_reap(pty.pid()); if (code < 0) std::this_thread::sleep_for(std::chrono::milliseconds(25)); }
        ok(code == 7, "the exit code comes back");
    }
#if !MAYAG_OS_WINDOWS
    {   // hand started where SIGINT is ignored (`hand &` from a script): ignored
        // signals survive exec, so the child must be given defaults back
        struct sigaction ign{}, was{};
        ign.sa_handler = SIG_IGN;
        sigemptyset(&ign.sa_mask);
        (void)::sigaction(SIGINT, &ign, &was);
        const hand::Pty sl{{.cols = 40, .rows = 5, .shell = "sleep", .args = {"5"}}};
        (void)::sigaction(SIGINT, &was, nullptr);
        bool stopped = false;
        if (sl.ok()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));   // sleep is up and on the tty
            sl.write("\x03");
            for (int i = 0; i < 40 && !stopped; ++i) {
                stopped = hand::pty_reap(sl.pid()) >= 0;
                if (!stopped) std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        }
        ok(stopped, "ctrl-C stops a child even when hand itself ignores SIGINT");
    }
    {   // LineFeeds (core/pty.hpp): a flood's LF -> CR LF taken over from the
        // kernel reads exactly as the kernel's would; ONLCR is back when the
        // flood rests; a raw-mode (-opost) program's LF stays bare.
        const hand::Pty fl{{.cols = 40, .rows = 5, .shell = "/bin/sh",
                            .args = {"-c", "yes yyyyyyyyyyyyyyy | head -n 40000; sleep 0.2; "
                                           "stty -a | tr ' ;' '\\n\\n' | grep 'onlcr'; stty -opost; printf 'a\\nb\\n'; stty opost; sleep 0.2"}}};
        std::string buf;
        bool alive = fl.ok();
        {
            hand::LineFeeds lf{fl.fd()};
            int quiet = 0;
            // bounded by time: a Mac's pty hands a flood over ~50 bytes a read, ten thousand reads and more
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (alive && buf.find("a\nb", buf.size() - std::min<std::size_t>(buf.size(), 64)) == std::string::npos &&
                   std::chrono::steady_clock::now() < end) {
                const std::size_t was = buf.size();
                alive = lf.read(buf);
                if (buf.size() != was) { quiet = 0; continue; }
                if (++quiet == 20) alive = lf.rest(buf);   // 20 ms quiet: the flood is over
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        const std::size_t end = buf.find("onlcr");
        std::size_t bare = 0, lines = 0;
        for (std::size_t i = 0; i < std::min(end, buf.size()); ++i)
            if (buf[i] == '\n') { ++lines; bare += i == 0 || buf[i - 1] != '\r'; }
        ok(lines >= 40000 && bare == 0, "a flood's line feeds come as CR LF, as the kernel's ONLCR makes them");
        ok(end != std::string::npos && end > 0 && buf[end - 1] != '-', "ONLCR is the kernel's again once the flood rests");
        ok(buf.find("a\nb") != std::string::npos, "a -opost program's LF stays a bare LF");
    }
#endif
}

}  // namespace hand::cli::checks

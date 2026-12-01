// hand::cli::checks — the injected shell integration in a real fish.

#include "suites.hpp"
#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>

#include <hand/core/shell.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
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

void fish_integration([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    // ── the injected script, in a REAL fish (bounded) ───────────────────
    if (const std::string fish_path = plat::find_program("/usr/bin/fish"); !fish_path.empty()) {
        const auto si = hand::shell_integration("/usr/bin/fish");
        hand::Term t{80, 10, hand::palette_of(hand::Config{})};
        t.set_prompt_protect(!si.reflow_aware);
        const hand::Pty pty{{.cols = 80, .rows = 10, .shell = "/usr/bin/fish", .env = si.env, .args = si.args}};
        const bool up = pty.ok();
        std::string buf;
        for (int i = 0; i < 40 && hand::pty_read(pty.fd(), buf, 50); ++i) {
            const auto fx = t.feed(buf); buf.clear();
            if (!fx.reply.empty()) pty.write(fx.reply);
            if (i == 10) pty.write("false\r");
            if (i == 20) pty.write("exit\r");
        }
        (void)t.feed(buf);
        int ran = 0, failed = 0;
        for (const auto& c : t.commands()) { ran += c.ran; failed += c.finished && c.exit_code == 1; }
        std::printf("    fish: %d command(s) recorded, %d failed\n", ran, failed);
        ok(up && ran >= 1 && failed >= 1, "fish is integrated without touching its config");
    }
    // ── an ssh typed at the shell shares hand's connection (the panel joins its login) ──
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path bin = fs::temp_directory_path(ec) / ("hand-ssh-stub-" + std::to_string(self_pid()));
        fs::create_directories(bin, ec);
        // the stub: `-G` answers as ssh does (configured when a ControlPath is given); otherwise it says how it was called
        if (FILE* f = std::fopen((bin / "ssh").string().c_str(), "w")) {
            std::fputs("#!/bin/sh\ncase \"$1\" in -G) case \"$*\" in *ControlPath*) echo 'controlmaster auto';; *) echo 'controlmaster false';; esac; exit 0;; esac\necho \"ARGS $*\"\n", f);
            std::fclose(f);
        }
        fs::permissions(bin / "ssh", fs::perms::owner_all, ec);
        const std::string path = bin.string() + ":" + (std::getenv("PATH") ? std::getenv("PATH") : "/usr/bin:/bin");
        for (const char* shell : {"/usr/bin/fish", "/opt/homebrew/bin/fish", "/bin/bash", "/bin/zsh"}) {
            if (!fs::exists(shell)) continue;
            const auto si = hand::shell_integration(shell);
            const std::string name = fs::path{shell}.filename().string();
            std::string script;
            if (name == "fish") {
                for (const auto& [k, v] : si.env) if (k == "XDG_DATA_DIRS") script = "source '" + v.substr(0, v.find(':')) + "/fish/vendor_conf.d/hand-shell-integration.fish'; ";
            } else if (name == "bash") {
                for (std::size_t i = 0; i + 1 < si.args.size(); ++i) if (si.args[i] == "--rcfile") script = "source '" + si.args[i + 1] + "'; ";
            } else {
                for (const auto& [k, v] : si.env) if (k == "ZDOTDIR") script = "source '" + v + "/.zshenv'; ";
            }
            if (script.empty()) continue;
            script += "ssh -p 33 example.org; ssh -o ControlPath=/mine h";
            const auto r = proc::run({"env", "PATH=" + path, "HAND_SSH_CONTROL=/ctl", "HOME=" + bin.string(), shell, "-i", "-c", script}, {}, 8000);
            const bool shared = r.out.find("ARGS -o ControlMaster=auto -o ControlPath=/ctl/%C -o ControlPersist=10m -p 33 example.org") != std::string::npos;
            const bool own = r.out.find("ARGS -o ControlPath=/mine h") != std::string::npos;
            if (!shared || !own) std::printf("    %s said: %s%s\n", name.c_str(), r.out.c_str(), r.err.substr(0, 300).c_str());
            ok(shared && own, ("an ssh typed in " + name + " joins hand's shared connection (the panel shares its login); your own ControlPath is left alone").c_str());
        }
        fs::remove_all(bin, ec);
    }
}

}  // namespace hand::cli::checks

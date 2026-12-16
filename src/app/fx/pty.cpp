// hand::fx — the ptys: start a program, write to it, resize it, and ask what
// runs in it. Every pty syscall hand makes from the app is here.

#include "fx.hpp"

#include <hand/core/platform.hpp>
#include <hand/core/shell.hpp>

#include <algorithm>

namespace hand::fx {

std::string resolved_shell(std::string shell) { return Pty::resolve_shell(std::move(shell)); }

App::Msg spawn(SessionId sid, Launch l) {
    PtySpec spec = std::move(l.spec);
    bool reflow_aware = false;
    if (!l.command_line.empty()) {   // the OS's runner: sh -c / cmd /c
        auto run = plat::command_runner();
        spec.shell = run.front();
        spec.args.assign(run.begin() + 1, run.end());
        spec.args.push_back(std::move(l.command_line));
    } else if (l.integrate) {
        spec.shell = Pty::resolve_shell(spec.shell);
        ShellLaunch si = shell_integration(spec.shell);   // writes the scripts beside $XDG_RUNTIME_DIR
        spec.env.insert(spec.env.end(), si.env.begin(), si.env.end());
        spec.args.insert(spec.args.end(), si.args.begin(), si.args.end());
        reflow_aware = si.reflow_aware;
    }
    PtyRef p = PtyRef::make(spec);
    App::Spawned s{.sid = sid, .reflow_aware = reflow_aware};
    if (p) s.pty = p.share();
    return App::Msg{std::move(s)};
}

void pty_write(mayag::CoOwned<Pty> pty, std::string bytes) { pty->write(bytes); }

void pty_resize(mayag::CoOwned<Pty> pty, int cols, int rows, int px_w, int px_h) {
    pty->resize(cols, rows, px_w, px_h);
}

std::optional<App::Msg> probe(std::vector<ProbeTab> tabs) {
    App::Probed out;
    bool changed = false;
    for (auto& t : tabs) {
        msg::TabProc tp{.sid = t.sid};
        if (t.pty) {
            const pid_t pg = pty_foreground((*t.pty)->fd());
            tp.proc = pg > 0 ? proc_name(pg) : t.was;
        }
        changed = changed || tp.proc != t.was;
        out.tabs.push_back(std::move(tp));
    }
    if (!changed) return std::nullopt;   // the common case: nothing to fold
    return App::Msg{std::move(out)};
}

}  // namespace hand::fx

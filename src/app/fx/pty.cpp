// hand::fx — the ptys: start a program, write to it, resize it, and ask what
// runs in it. Every pty syscall hand makes from the app is here.

#include "fx.hpp"

#include <hand/core/platform.hpp>
#include <hand/core/shell.hpp>

#include <algorithm>

namespace hand::fx {

namespace {

struct Started { PtyRef pty; bool reflow_aware = false; };

/// The Launch on a new pty: conhost and the shell's process, here and now
/// (on the task this runs on, never the UI thread).
Started start(Launch l) {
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
    return {PtyRef::make(spec), reflow_aware};
}

}  // namespace

void spawn(Sink out, SessionId sid, Launch l) {
    const Started st = start(std::move(l));
    App::Spawned s{.sid = sid, .reflow_aware = st.reflow_aware};
    if (st.pty) s.pty = st.pty.share();
    out.send(std::move(s));
}

void warm(Sink out, Launch l) {
    const Started st = start(std::move(l));
    App::SpareReady s{.reflow_aware = st.reflow_aware};
    if (st.pty) s.pty = st.pty.share();
    out.send(std::move(s));
}

void pty_write(mayag::CoOwned<Pty> pty, std::string bytes) { pty->write(bytes); }
void pty_release(mayag::CoOwned<Pty> pty) { (void)pty; }   // the parameter's destructor is the work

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

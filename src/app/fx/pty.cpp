// hand::fx — the ptys: start a program, write to it, resize it, and ask what
// runs in it. Every pty syscall hand makes from the app is here.

#include "fx.hpp"

#include <hand/core/platform.hpp>
#include <hand/core/shell.hpp>

#include <algorithm>
#include <mutex>
#include <thread>

namespace hand::fx {

namespace {

/// One shell kept started and waiting (where plat::shell_start_is_slow: on
/// Windows PowerShell takes ~600 ms to come up, so a new tab/pane would show
/// nothing for that long). It is
/// handed out to the next launch that asks for exactly the same program, in
/// the same directory, and a replacement starts at once. A launch that does
/// not match starts cold, and the spare is re-aimed at it (the next one
/// from the same place is then instant). Never destroyed: a static teardown
/// racing the pty table would be worse than the OS reaping one idle shell.
struct Spare {
    std::mutex mu;
    PtyRef pty;
    PtySpec spec;
    bool warming = false;
    std::thread th;
};
Spare& spare() { static Spare* s = new Spare; return *s; }

bool same_program(const PtySpec& a, const PtySpec& b) {
    return a.shell == b.shell && a.args == b.args && a.env == b.env && a.cwd == b.cwd;
}

PtyRef take_spare(const PtySpec& spec) {
    Spare& s = spare();
    std::lock_guard lk{s.mu};
    if (s.pty && same_program(s.spec, spec)) return std::exchange(s.pty, PtyRef{});
    return {};
}

void warm_spare(const PtySpec& spec) {
    Spare& s = spare();
    std::unique_lock lk{s.mu};
    if (s.warming || (s.pty && same_program(s.spec, spec))) return;
    s.pty.reset();   // aimed elsewhere: this one is stale
    s.warming = true;
    // `warming` was false, so the previous worker has left its locked section:
    // joining it (after the unlock) is immediate. The new thread is created and
    // stored under the lock, so no second caller can assign over a joinable one.
    std::thread old = std::move(s.th);
    s.th = std::thread([spec] {
        PtyRef p = PtyRef::make(spec);
        Spare& sp = spare();
        std::lock_guard g{sp.mu};
        sp.pty = std::move(p);
        sp.spec = spec;
        sp.warming = false;
    });
    lk.unlock();
    if (old.joinable()) old.join();
}

}  // namespace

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
    PtyRef p;
    // the plain interactive shell (no -e command) comes from the spare when one waits
    const bool plain = l.command_line.empty() && l.integrate && plat::shell_start_is_slow();
    if (plain) {
        p = take_spare(spec);
        if (p) p->resize(spec.cols, spec.rows);   // it started at the size of the pane before
    }
    if (!p) p = PtyRef::make(spec);
    if (plain && p) warm_spare(spec);
    App::Spawned s{.sid = sid, .reflow_aware = reflow_aware};
    if (p) s.pty = p.share();
    return App::Msg{std::move(s)};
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

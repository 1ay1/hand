// hand::fx — the ptys: start a program, write to it, resize it, and ask what
// runs in it. Every pty syscall hand makes from the app is here.

#include "fx.hpp"

#include <hand/core/ipc.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/keep.hpp>
#include <hand/core/kept.hpp>
#include <hand/core/shell.hpp>
#include <hand/ssh/remote.hpp>

#include <algorithm>
#include <chrono>
#include <mayag/core/sync.hpp>

namespace hand::fx {

namespace {

constexpr std::string_view kLayoutWho = "hand window";   ///< who the window's layout is kept as (layout_kept.cpp)

struct Started { PtyRef pty; bool reflow_aware = false; std::string pack; std::string place, note; bool resumed = false;
                 std::uint64_t kept_tab = 0; std::string kept_address; std::string refused; };

/// A keeper tab, taken over: empty when it could not be had (the caller
/// then starts its own -- a tab that does not outlive the window beats none).
Started take(std::optional<kept::Taken> t, bool reflow_aware, const std::string& address) {
    if (!t) return {};
    auto p = mayag::CoOwned<Pty>::make(t->pty);
    if (!p->ok()) return {};
    return {.pty = PtyRef{std::move(p)}, .reflow_aware = reflow_aware, .pack = std::move(t->pack), .kept_tab = t->tab, .kept_address = address};
}

/// The Launch on a new pty: conhost and the shell's process, here and now
/// (on the task this runs on, never the UI thread).
Started start(Launch l, bool spare = false) {
    if (l.adopt != 0) {   // the last window's tab: its shell is already running
        std::string why;
        if (Started st = take(kept::attach(l.adopt, l.spec.cols, l.spec.rows, kept::kNothing, kept::Want{.address = l.keep_address, .ask = l.ask}, &why),
                              false, l.keep_address);
            st.pty)
            return st;
        if (l.ask) return {.refused = why.empty() ? std::string{"the keeper did not hand it over"} : why};
        l.adopt = 0;   // gone meanwhile (or taken by another window): a fresh shell in its place
    }
    PtySpec spec = std::move(l.spec);
    bool reflow_aware = false;
    std::string note;
    if (!l.place.empty() && l.ssh && l.keep) {
        // the host's keeper: this one reaches it by ssh to the same
        // destination, then opens the tab there: its login shell, in
        // `spec.cwd` there. ssh's questions (a password, a new host key) go
        // to the window when it shows them (Launch::asks); else BatchMode --
        // such a host is plain ssh, or reached once with `hand keep --reach`
        std::vector<std::string> dest;
        ssh_destination(l.ssh->host, l.ssh->book, dest);
        std::string why;
        // this machine's keeper, or the newer one beside it when it is too old
        const std::optional<std::string> keeper = kept::places_address(l.keep_address, &why);
        if (!dest.empty() && keeper) {
            const std::string to = dest.back();
            dest.pop_back();
            if (!l.asks) dest.insert(dest.end(), {"-o", "BatchMode=yes"});
            // the relay is ssh -T, which marks its packets bulk: it carries keys
            const auto fast = remote::latency_opts(l.ssh->book);
            dest.insert(dest.end(), fast.begin(), fast.end());
            const auto bulk = remote::bulk_opts(l.ssh->book);   // ...and whole screens, when a tab comes over
            dest.insert(dest.end(), bulk.begin(), bulk.end());
            if (kept::reach(l.place, keep::ssh_recipe(to, dest), kept::Want{.address = *keeper}, &why)) {
                // going back to a host that kept tabs no window shows: the first of
                // them, instead of yet another shell (the rest follow, KeptTabs)
                if (l.resume)
                    for (const kept::Row& r : kept::list(*keeper))
                        if (r.place == l.place && !r.shown)
                            if (Started st = take(kept::attach(r.id, spec.cols, spec.rows, kept::kNothing, kept::Want{.address = *keeper}), false, *keeper);
                                st.pty) {
                                st.place = l.place;
                                st.resumed = true;
                                return st;
                            }
                Started st = take(kept::open(PtySpec{.cols = spec.cols, .rows = spec.rows, .cwd = spec.cwd},
                                             kept::Want{.address = *keeper, .place = l.place}, &why), false, *keeper);
                if (st.pty) {
                    st.place = l.place;
                    return st;
                }
            }
        }
        note = why.empty() ? "it could not be reached" : why;
        spec.cwd.clear();   // a folder there, not here: ssh's command carries it
    }
    if (l.ssh) {
        // ssh_argv may create ssh's control-socket directory: built here, not in update
        const auto argv = ssh_argv(l.ssh->host, l.ssh->book, l.ssh->flags);
        spec.shell = "ssh";
        spec.args.assign(argv.begin() + 1, argv.end());
    } else if (!l.command_line.empty()) {   // the OS's runner: sh -c / cmd /c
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
    if (l.keep)
        if (Started st = take(kept::open(spec, kept::Want{.address = l.keep_address, .ephemeral = spare}), reflow_aware, l.keep_address); st.pty) {
            st.note = std::move(note);
            return st;
        }
    return {.pty = PtyRef::make(spec), .reflow_aware = reflow_aware, .note = std::move(note)};
}

}  // namespace

void spawn(Sink out, SessionId sid, Launch l) {
    const bool asked = l.ask;
    Started st = start(std::move(l));
    App::Spawned s{.sid = sid, .reflow_aware = st.reflow_aware, .pack = std::move(st.pack), .place = std::move(st.place), .note = std::move(st.note),
                   .resumed = st.resumed, .kept_tab = st.kept_tab, .kept_address = std::move(st.kept_address), .asked = asked,
                   .refused = std::move(st.refused)};
    if (st.pty) {
        s.kept = st.pty->is_kept();
        s.origin = st.pty->origin();
        s.pty = st.pty.share();
    }
    out.send(std::move(s));
}

void warm(Sink out, Launch l) {
    Started st = start(std::move(l), true);
    App::SpareReady s{.reflow_aware = st.reflow_aware, .kept_tab = st.kept_tab, .kept_address = std::move(st.kept_address)};
    if (st.pty) {
        s.kept = st.pty->is_kept();
        s.pty = st.pty.share();
    }
    out.send(std::move(s));
}

std::optional<App::Msg> pty_flush(mayag::CoOwned<Pty> pty, SessionId sid) {
    if (pty->flush()) return std::nullopt;
    return App::Msg{App::PtyWaits{sid}};
}
std::optional<App::Msg> pty_write(mayag::CoOwned<Pty> pty, std::string bytes, SessionId sid) {
    pty->write(bytes);
    return pty_flush(std::move(pty), sid);
}
void pty_release(mayag::CoOwned<Pty> pty) { pty->end(); }   // closed, not detached; the parameter's destructor is the work
void pty_let_go(mayag::CoOwned<Pty>) {}   // put away, not closed: the destructor detaches and the program stays in the keeper
void pty_claim(mayag::CoOwned<Pty> pty) { pty->claim(); }
void pty_name(mayag::CoOwned<Pty> pty, std::string title) { pty->name(std::move(title)); }
void pty_checkpoint(mayag::CoOwned<Pty> pty, std::uint64_t at, std::string pack) {
    // the window is leaving: this one goes even if another is on its way, but
    // a keeper that takes nothing does not hold the window open
    pty->drain(std::chrono::seconds(1));
    (void)pty->checkpoint(at, std::move(pack));
}
void pty_checkpoint_live(Sink out, mayag::CoOwned<Pty> pty, std::uint64_t at, std::string pack, SessionId sid) {
    pty->drain();   // the one before it: behind a backlog this would be skipped (kept::checkpoint)
    if (!pty->checkpoint(at, std::move(pack))) {
        out.send(App::ScreenUnsaved{sid});
        return;
    }
    pty->drain();
}

void kept_tabs(Sink out, std::string address, std::string place) {
    App::KeptTabs k{.place = place};
    // at start (no place): with no keeper running -- after a reboot -- the
    // tabs are on its disk, and only a keeper reads them. The window's first
    // tab would start one a moment later anyway
    if (place.empty()) (void)keep::ensure(address);
    // this machine's keeper, and the one beside it (an old keeper's: tabs on
    // other machines, kept::places_address)
    for (const std::string& a : {address, kept::beside(address)}) {
        std::map<std::string, std::string> layouts;
        for (const kept::Row& r : kept::list(a, a == address ? &layouts : nullptr))
            if (!r.shown && (place.empty() || r.place == place)) {
                k.tabs.push_back({.id = r.id, .title = r.title, .cwd = r.cwd, .program = r.program, .place = r.place, .address = a});
                k.restarted = k.restarted || r.restored;
            }
        if (const auto it = layouts.find(std::string{kLayoutWho}); it != layouts.end()) k.layout = it->second;
    }
    out.send(std::move(k));
}

void save_layout(std::string address, std::string blob) { (void)kept::save_layout(address, std::string{kLayoutWho}, blob); }
void save_layout_live(Sink out, std::string address, std::string blob) {
    if (!kept::save_layout(address, std::string{kLayoutWho}, blob)) out.send(App::LayoutUnsaved{});
}

void away_check(Sink out, msg::KeptTab t) {
    // just put away, it may still be ours a moment (the pty's detach is on its
    // way on the world lane): an undo pressed at once waits for it, ~1 s at most
    bool alive = false, silent = false;
    for (int tries = 0; tries < 50 && !alive; ++tries) {
        bool there = false;
        for (const kept::Row& r : kept::list(t.address))
            if (r.id == t.id) {
                there = true;
                alive = !r.shown;
                if (!r.title.empty()) t.title = r.title;
            }
        if (!there) {   // ended -- or the keeper is too busy to say
            const std::string at = t.address.empty() ? ipc::keep_address() : t.address;
            silent = ipc::Conn::connect(at).ok() && !keep::status(at);
            break;
        }
        if (!alive) mayag::pause_for(std::chrono::milliseconds(20));
    }
    out.send(App::AwayBack{.tab = std::move(t), .alive = alive, .silent = silent});
}

std::optional<App::Msg> pty_resize(mayag::CoOwned<Pty> pty, int cols, int rows, int px_w, int px_h, SessionId sid) {
    pty->resize(cols, rows, px_w, px_h);
    return pty_flush(std::move(pty), sid);
}

std::optional<App::Msg> probe(std::vector<ProbeTab> tabs) {
    App::Probed out;
    bool changed = false;
    for (auto& t : tabs) {
        msg::TabProc tp{.sid = t.sid};
        if (t.pty) {
            const pid_t pg = pty_foreground((*t.pty)->fd());
            tp.proc = pg > 0 ? proc_name(pg) : t.was;
            if (t.want_cwd) {   // the shell never said where it is: ask the OS
                tp.cwd = proc_cwd((*t.pty)->pid());
                if (tp.cwd.empty()) tp.cwd = t.was_cwd;
            }
            // an `ssh host` in the foreground: who it talks to -- and whether
            // ssh is the tab's program itself (a kept ssh tab, adopted)
            if (t.watch_ssh && pg > 0 && (tp.proc == "ssh" || tp.proc == "autossh")) {
                tp.remote = ssh_destination(proc_argv(pg));
                tp.launched = tp.remote && pg == (*t.pty)->pid();
            }
        }
        changed = changed || tp.proc != t.was || tp.cwd != t.was_cwd || tp.remote.has_value() != t.had_remote || tp.remote.has_value();
        out.tabs.push_back(std::move(tp));
    }
    if (!changed) return std::nullopt;   // the common case: nothing to fold
    return App::Msg{std::move(out)};
}

}  // namespace hand::fx

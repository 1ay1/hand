// hand::App — what a coding agent in a terminal changed (docs/VISION.md, rule 11).
//
// A terminal whose foreground program is a coding agent gets a baseline: a
// snapshot of the git tree holding its folder, taken when the agent appears.
// While the agent runs (or its review tab is open) the tree is snapshotted
// again about once a second and diffed against the baseline: the changed
// files, with +/- counts, are the terminal's -- shown on its tab, marked in
// its file panel, and laid out file by file in its review tab (ctrl+shift+d).
// Any agent, local or over ssh; nothing installed, no hooks needed.

#include "detail.hpp"
#include "fx/fx.hpp"

#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {

/// The agent a foreground process (or the tab's title) names; "" none.
std::string agent_named(const Session& se) {
    static constexpr std::array<std::string_view, 12> kAgents{
        "claude", "codex", "aider", "gemini", "opencode", "goose", "amp", "cursor-agent", "crush", "qwen", "droid", "copilot"};
    const auto low = [](std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; };
    const std::string p = low(se.proc);
    for (const auto a : kAgents) if (p == a || p.rfind(std::string{a} + "-", 0) == 0) return std::string{a};
    // node-based CLIs show up as `node`: their title says who they are
    if (p == "node" || p == "bun" || p == "python" || p == "python3") {
        const std::string t = low(se.title);
        for (const auto a : kAgents) if (t.find(a) != std::string::npos) return std::string{a};
    }
    return {};
}

/// Where a terminal is: its machine and its shell's folder.
struct Where_ { std::optional<Host> host; std::string dir; };
Where_ where_of(const Model& m, const Session& se) {
    const std::string cwd = se.term ? se.term->cwd() : std::string{};
    if (const auto& r = remote_of(se); r && !se.link.dropped) {
        const Host h = m.ssh.book.find(r->alias) ? *m.ssh.book.find(r->alias) : *r;
        const std::string ch = se.term ? se.term->cwd_host() : std::string{};
        const bool remote_cwd = !cwd.empty() && !ch.empty() && ch != "localhost" && ch != m.env.host_name;
        return {h, remote_cwd ? cwd : std::string{"."}};
    }
    return {std::nullopt, cwd.empty() ? m.env.cwd : cwd};
}

App::Cmd take_baseline(Model& m, Session& se, std::string name) {
    se.agent = {};
    se.agent.name = std::move(name);
    se.agent.asking = true;
    if (m.cfg.demo) return {};
    const auto w = where_of(m, se);
    return App::Cmd::task(fx::agent_baseline, se.sid, w.host, m.ssh.book, w.dir, se.agent.name);
}

/// The review tab showing terminal `sid`'s changes, if any.
std::optional<std::size_t> review_tab_of(const Model& m, SessionId sid) {
    for (std::size_t i = 0; i < m.tab_count(); ++i) if (m.at(i).review && m.at(i).review_of == sid) return i;
    return std::nullopt;
}

/// Ask for the selected file's diff when it (or the snapshot) changed.
App::Cmd want_diff(Model& m, Session& rv) {
    const auto t = m.tabs.find(rv.review_of);
    if (!t) return {};
    const Session& se = m.at(*t);
    const auto& a = se.agent;
    if (a.files.empty() || a.base.empty() || a.now.empty()) { rv.review_diff.clear(); rv.review_diff_key.clear(); return {}; }
    rv.review_sel = std::clamp(rv.review_sel, 0, static_cast<int>(a.files.size()) - 1);
    const auto& f = a.files[static_cast<std::size_t>(rv.review_sel)];
    std::string key = f.path + '\x1f' + a.now;
    if (key == rv.review_diff_key || m.cfg.demo) return {};
    rv.review_diff_key = key;
    const auto w = where_of(m, se);
    return App::Cmd::task(fx::agent_diff, rv.sid, w.host, m.ssh.book, a.root, a.base, a.now, f.path, std::move(key));
}

}  // namespace

App::Cmd App::agent_sync(Model& m) {
    std::vector<Cmd> cmds;
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        Session& se = m.at(i);
        if (se.file || se.page() || !se.pty) continue;
        const std::string name = agent_named(se);
        // a new agent in this terminal: changes are counted from now
        if (!name.empty() && name != se.agent.name) cmds.push_back(take_baseline(m, se, name));
    }
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, AgentBaseline b) {
    const auto i = m.tabs.find(b.sid);
    if (!i) return {};
    Session& se = m.at(*i);
    se.agent.asking = false;
    se.agent.error = b.error;
    se.agent.root = b.root;
    se.agent.base = b.base;
    if (b.base.empty()) return {};
    return update(m, AgentPoll{});   // the first count at once
}

App::Cmd App::update(Model& m, AgentPoll) {
    std::vector<Cmd> cmds;
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        Session& se = m.at(i);
        auto& a = se.agent;
        if (a.base.empty() || a.asking || m.cfg.demo) continue;
        const bool running = !agent_named(se).empty();
        if (!running && !review_tab_of(m, se.sid)) continue;   // done, and nobody is looking: no more polling
        a.asking = true;
        const auto w = where_of(m, se);
        cmds.push_back(Cmd::task(fx::agent_changes, se.sid, w.host, m.ssh.book, a.root, a.base));
    }
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, AgentChanges c) {
    const auto i = m.tabs.find(c.sid);
    if (!i) return {};
    Session& se = m.at(*i);
    auto& a = se.agent;
    a.asking = false;
    if (c.base != a.base) return {};   // a newer baseline since
    if (!c.error.empty()) { a.error = c.error; return {}; }
    // the file it touched last: the first whose counts moved
    for (const auto& f : c.files) {
        const auto it = std::find_if(a.files.begin(), a.files.end(), [&](const auto& g) { return g.path == f.path; });
        if (it == a.files.end() || it->added != f.added || it->removed != f.removed || it->status != f.status) { a.last = f.path; break; }
    }
    a.files = std::move(c.files);
    a.now = std::move(c.now);
    a.error.clear();
    if (const auto r = review_tab_of(m, c.sid)) return want_diff(m, m.at(*r));
    return {};
}

App::Cmd App::update(Model& m, ToggleReview) {
    if (m.tab().review) {   // on it: done
        return update(m, CloseTab{TabIndex{m.active()}, Confirm::given});
    }
    Session* t = const_cast<Session*>(terminal_of(m, m.tab()));
    if (!t || t->file || t->page()) return {};
    const SessionId tsid = t->sid;
    std::vector<Cmd> cmds;
    // no agent seen here yet: watch from now, whoever is going to change things
    if (t->agent.base.empty() && !t->agent.asking) cmds.push_back(take_baseline(m, *t, t->agent.name.empty() ? std::string{} : t->agent.name));
    if (const auto r = review_tab_of(m, tsid)) {
        cmds.push_back(update(m, SelectTab{TabIndex{*r}}));
        return Cmd::batch(std::move(cmds));
    }
    Session se;
    se.sid = m.session_ids.next();
    se.opened_at = m.time;
    se.term = std::make_shared<Term>(2, 1, m.palette, 0, m.env.entropy ^ se.sid.get());   // a blank screen for every "active tab" query
    se.title = "Review";
    se.review = true;
    se.review_of = tsid;
    const auto ti = m.tabs.find(tsid);
    const bool first_split = m.tab_count() == 1 && !m.cfg.strip_always();
    const std::size_t at = m.tabs.insert((ti ? *ti : m.active()) + 1, std::move(se));   // beside its terminal
    m.strip.switch_dir = 1;
    activate(m, at);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    if (first_split && !m.cfg.motion) m.strip.t = 1.0f;
    m.pane.ui.focused = false;
    fit(m);
    cmds.push_back(SetTitle{"Review"});
    cmds.push_back(want_diff(m, m.tab()));
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, ReviewPick p) {
    Session& rv = m.tab();
    if (!rv.review) return {};
    rv.review_sel = p.index;
    return want_diff(m, rv);
}

App::Cmd App::update(Model& m, ReviewKey k) {
    Session& rv = m.tab();
    if (!rv.review) return {};
    const auto t = m.tabs.find(rv.review_of);
    const int n = t ? static_cast<int>(m.at(*t).agent.files.size()) : 0;
    switch (k.key) {
        case Key::down: case Key::j: if (n) rv.review_sel = std::min(rv.review_sel + 1, n - 1); return want_diff(m, rv);
        case Key::up: case Key::k: if (n) rv.review_sel = std::max(rv.review_sel - 1, 0); return want_diff(m, rv);
        case Key::escape: return update(m, CloseTab{TabIndex{m.active()}, Confirm::given});
        case Key::enter: {   // the file, in an editor tab of the agent's terminal, at its first change
            if (!t || n == 0) return {};
            const Session& se = m.at(*t);
            const auto& f = se.agent.files[static_cast<std::size_t>(std::clamp(rv.review_sel, 0, n - 1))];
            if (f.status == 'D') return {};
            int line = -1;
            for (const auto& d : rv.review_diff) if (d.op == DiffLine::Op::add && d.new_no > 0) { line = d.new_no - 1; break; }
            const auto w = where_of(m, se);
            const std::string path = se.agent.root + "/" + f.path;
            activate(m, *t);   // opened FROM the agent's terminal: it belongs to it (rule 6)
            return update(m, OpenFile{.path = path, .line = line, .host = w.host});
        }
        default: return {};
    }
}

App::Cmd App::update(Model& m, ReviewDiff d) {
    const auto i = m.tabs.find(d.sid);
    if (!i) return {};
    Session& rv = m.at(*i);
    if (d.key != rv.review_diff_key) return {};
    rv.review_diff = std::move(d.lines);
    return {};
}

}  // namespace hand

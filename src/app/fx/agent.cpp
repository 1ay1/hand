// hand::fx — what a coding agent changed (docs/VISION.md, rule 11).
//
// A snapshot of a git working tree as a tree object, made through a private
// index: copy the repo's index (its stat cache makes `git add -A` cheap),
// add everything (tracked, untracked; ignored files stay out), write-tree.
// The user's index, stash and refs are never touched. The same POSIX sh
// script runs locally and on an ssh host (over its shared connection), so
// both behave the same. Nothing is installed anywhere.

#include "fx.hpp"

#include <hand/core/proc.hpp>
#include <hand/ssh/remote.hpp>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace hand::fx {

namespace {

// $1: a folder in the tree. Prints the tree's top, then the snapshot's id.
constexpr const char* kSnapshot =
    "cd \"$1\" 2>/dev/null || exit 3; top=$(git rev-parse --show-toplevel 2>/dev/null) || exit 4; cd \"$top\" || exit 3; "
    "idx=$(git rev-parse --git-path index); tmp=$(mktemp \"${TMPDIR:-/tmp}/hand-agent.XXXXXX\") || exit 5; "
    "trap 'rm -f \"$tmp\"' EXIT; [ -f \"$idx\" ] && cp \"$idx\" \"$tmp\" || rm -f \"$tmp\"; "
    "export GIT_INDEX_FILE=\"$tmp\"; git add -A >/dev/null 2>&1 || exit 6; t=$(git write-tree) || exit 6; "
    "echo \"$top\"; echo \"$t\"";

// $1: the tree's top, $2: the base tree. A fresh snapshot, then
// `--numstat` and `--name-status` of base..now (NUL-separated).
constexpr const char* kChanges =
    "cd \"$1\" 2>/dev/null || exit 3; "
    "idx=$(git rev-parse --git-path index); tmp=$(mktemp \"${TMPDIR:-/tmp}/hand-agent.XXXXXX\") || exit 5; "
    "trap 'rm -f \"$tmp\"' EXIT; [ -f \"$idx\" ] && cp \"$idx\" \"$tmp\" || rm -f \"$tmp\"; "
    "export GIT_INDEX_FILE=\"$tmp\"; git add -A >/dev/null 2>&1 || exit 6; t=$(git write-tree) || exit 6; "
    "echo \"$t\"; git diff --no-renames --numstat -z \"$2\" \"$t\"; printf '\\001'; git diff --no-renames --name-status -z \"$2\" \"$t\"";

// $1 top, $2 a, $3 b, $4 path: the file's unified diff, 3 lines of context.
constexpr const char* kDiff = "cd \"$1\" 2>/dev/null || exit 3; git diff --no-color --no-renames -U3 \"$2\" \"$3\" -- \"$4\"";

proc::Result run_sh(const std::optional<Host>& host, const HostBook& book, const char* script, const std::vector<std::string>& args, int ms) {
    if (host) return remote::exec_sh(*host, book, script, args, {}, ms);
    std::vector<std::string> argv = {"/bin/sh", "-c", script, "sh"};
    argv.insert(argv.end(), args.begin(), args.end());
    return proc::run(argv, {}, ms);
}

std::string line_at(const std::string& s, std::size_t& at) {
    const std::size_t e = s.find('\n', at);
    std::string l = s.substr(at, e == std::string::npos ? std::string::npos : e - at);
    at = e == std::string::npos ? s.size() : e + 1;
    return l;
}

std::string why(const proc::Result& x) {
    if (!x.started) return "could not run git";
    if (x.timed_out) return "git took too long";
    switch (x.code) {
        case 3: return "the folder is gone";
        case 4: return "not in a git working tree";
        default: return x.err.empty() ? "git failed" : x.err.substr(0, x.err.find('\n'));
    }
}

}  // namespace

void agent_baseline(Sink out, SessionId sid, std::optional<Host> host, HostBook book, std::string dir, std::string name) {
    App::AgentBaseline r{.sid = sid, .name = std::move(name)};
    const auto x = run_sh(host, book, kSnapshot, {dir}, 20000);
    if (!x.started || x.code != 0) { r.error = why(x); out.send(App::Msg{std::move(r)}); return; }
    std::size_t at = 0;
    r.root = line_at(x.out, at);
    r.base = line_at(x.out, at);
    if (r.base.empty()) r.error = "git wrote no tree";
    out.send(App::Msg{std::move(r)});
}

void agent_changes(Sink out, SessionId sid, std::optional<Host> host, HostBook book, std::string root, std::string base) {
    App::AgentChanges r{.sid = sid, .base = base};
    const auto x = run_sh(host, book, kChanges, {root, base}, 20000);
    if (!x.started || x.code != 0) { r.error = why(x); out.send(App::Msg{std::move(r)}); return; }
    std::size_t at = 0;
    r.now = line_at(x.out, at);
    const std::size_t split = x.out.find('\001', at);
    const std::string num = x.out.substr(at, split == std::string::npos ? std::string::npos : split - at);
    const std::string st = split == std::string::npos ? std::string{} : x.out.substr(split + 1);
    // numstat -z: "added\tremoved\tpath\0" ("-\t-" for binary)
    for (std::size_t a = 0; a < num.size();) {
        const std::size_t z = num.find('\0', a);
        const std::string rec = num.substr(a, z == std::string::npos ? std::string::npos : z - a);
        a = z == std::string::npos ? num.size() : z + 1;
        const std::size_t t1 = rec.find('\t'), t2 = t1 == std::string::npos ? t1 : rec.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        Session::AgentChange c;
        c.added = rec[0] == '-' ? 0 : std::atoi(rec.c_str());
        c.removed = rec[t1 + 1] == '-' ? 0 : std::atoi(rec.c_str() + t1 + 1);
        c.path = rec.substr(t2 + 1);
        r.files.push_back(std::move(c));
    }
    // name-status -z: "S\0path\0"
    for (std::size_t a = 0; a < st.size();) {
        const std::size_t z1 = st.find('\0', a);
        if (z1 == std::string::npos) break;
        const std::size_t z2 = st.find('\0', z1 + 1);
        const char s = st[a];
        const std::string p = st.substr(z1 + 1, z2 == std::string::npos ? std::string::npos : z2 - z1 - 1);
        a = z2 == std::string::npos ? st.size() : z2 + 1;
        for (auto& c : r.files) if (c.path == p) c.status = s;
    }
    std::sort(r.files.begin(), r.files.end(), [](const auto& p, const auto& q) { return p.path < q.path; });
    out.send(App::Msg{std::move(r)});
}

void agent_diff(Sink out, SessionId sid, std::optional<Host> host, HostBook book, std::string root, std::string a, std::string b,
                std::string path, std::string key) {
    App::ReviewDiff r{.sid = sid, .key = std::move(key)};
    const auto x = run_sh(host, book, kDiff, {root, a, b, path}, 20000);
    if (x.started && x.code == 0) {
        // unified diff -> lines: hunks only, numbered from their @@ headers
        int on = 0, nn = 0;
        bool in_hunk = false;
        for (std::size_t at = 0; at < x.out.size();) {
            std::string l = line_at(x.out, at);
            if (l.rfind("@@", 0) == 0) {
                const int o = std::atoi(l.c_str() + l.find('-') + 1), n = std::atoi(l.c_str() + l.find('+') + 1);
                on = o; nn = n; in_hunk = true;
                continue;
            }
            if (!in_hunk || l.empty() || l[0] == '\\') continue;
            const std::string text = l.substr(1);
            if (l[0] == '+') r.lines.push_back({mayag::dsl::DiffLine::Op::add, text, 0, nn++});
            else if (l[0] == '-') r.lines.push_back({mayag::dsl::DiffLine::Op::del, text, on++, 0});
            else r.lines.push_back({mayag::dsl::DiffLine::Op::same, text, on++, nn++});
        }
    }
    out.send(App::Msg{std::move(r)});
}

}  // namespace hand::fx

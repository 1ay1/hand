// hand::fx — the file pane's changes to the files: make, rename, trash,
// duplicate, copy / move, paste, undo. Local ones are std::filesystem (and
// the OS Trash, hand::proc::trash); remote ones one POSIX sh script over the
// host's kept-open channel (hand::remote::exec_sh), names passed as $1..
// (never spliced in). Each answers PaneDone with how to take it back.
//
// Names never collide: a paste or a duplicate next to a name already there
// gets "name copy.ext", "name copy 2.ext" (Finder's spelling); a move onto
// an existing name refuses rather than overwrite.

#include "fx.hpp"

#include <hand/core/proc.hpp>
#include <hand/ssh/remote.hpp>
#include <hand/ssh/sftp.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace hand::fx {

namespace {

namespace fs = std::filesystem;

std::string leaf(const std::string& p) {
    std::string s = p;
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    const auto k = s.find_last_of("/\\");
    return k == std::string::npos ? s : s.substr(k + 1);
}
std::string parent_of(const std::string& p) {
    std::string s = p;
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    const auto k = s.find_last_of("/\\");
    if (k == std::string::npos) return {};
    return k == 0 ? s.substr(0, 1) : s.substr(0, k);
}
std::string join(const std::string& dir, const std::string& name) {
    if (dir.empty()) return name;
    return dir.back() == '/' || dir.back() == '\\' ? dir + name : dir + "/" + name;
}
/// "n items" / the one name, for a title.
std::string count_of(const std::vector<std::string>& ps) {
    return ps.size() == 1 ? leaf(ps[0]) : std::to_string(ps.size()) + " items";
}

// ── local ───────────────────────────────────────────────────────────────

/// The first free "name copy.ext", "name copy 2.ext"... in `dir` (or `name`
/// itself when `keep_first` and it is free).
std::string free_name(const fs::path& dir, const std::string& name, bool keep_first) {
    std::error_code ec;
    if (keep_first && !fs::exists(fs::symlink_status(dir / name, ec))) return name;
    const fs::path n{name};
    const bool is_dir = fs::is_directory(fs::symlink_status(dir / name, ec));
    const std::string stem = is_dir || n.stem().empty() ? name : n.stem().string();
    const std::string ext = is_dir || n.stem().empty() ? std::string{} : n.extension().string();
    for (int k = 1; k < 10000; ++k) {
        const std::string cand = stem + (k == 1 ? " copy" : " copy " + std::to_string(k)) + ext;
        if (!fs::exists(fs::symlink_status(dir / cand, ec))) return cand;
    }
    return name + " copy";
}

std::string copy_local(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (fs::is_directory(fs::symlink_status(from, ec)))
        fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    else
        fs::copy(from, to, fs::copy_options::copy_symlinks, ec);
    return ec ? ec.message() : std::string{};
}
std::string move_local(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (fs::exists(fs::symlink_status(to, ec))) return "\u201C" + to.filename().string() + "\u201D is already there";
    fs::rename(from, to, ec);
    if (!ec) return {};
    if (ec != std::errc::cross_device_link) return ec.message();
    if (const auto err = copy_local(from, to); !err.empty()) return err;
    fs::remove_all(from, ec);
    return ec ? ec.message() : std::string{};
}

App::PaneDone local_op(const PaneChange& c) {
    using K = PaneChange::Kind;
    using U = PaneUndo::Kind;
    App::PaneDone d;
    std::error_code ec;
    switch (c.kind) {
        case K::create: {
            const bool folder = !c.to.empty() && (c.to.back() == '/' || c.to.back() == '\\');
            std::string path = c.to;
            while (path.size() > 1 && (path.back() == '/' || path.back() == '\\')) path.pop_back();
            const fs::path p{path};
            if (fs::exists(fs::symlink_status(p, ec))) { d.error = "\u201C" + p.filename().string() + "\u201D is already here"; break; }
            // a/b/c.txt makes a/ and a/b/ too; the first of them is what undo removes
            fs::path top = p;
            while (top.has_parent_path() && !fs::exists(top.parent_path(), ec)) top = top.parent_path();
            fs::create_directories(folder ? p : p.parent_path(), ec);
            if (ec) { d.error = ec.message(); break; }
            if (!folder) {
                std::ofstream f(p, std::ios::binary | std::ios::app);
                if (!f) { d.error = "could not create it"; break; }
            }
            d.title = (folder ? "Made folder " : "Made ") + p.filename().string();
            d.select = path;
            d.undo = {U::remove, {top.string()}, {}};
            d.undo_label = "new " + std::string{folder ? "folder" : "file"};
            break;
        }
        case K::rename: {
            if (c.from.empty()) break;
            const fs::path from{c.from[0]}, to{c.to};
            // a case-only rename on a case-insensitive disk is the same entry: rename via a temp name
            const bool case_only = from != to && fs::equivalent(from, to, ec);
            if (case_only) {
                const fs::path tmp = from.parent_path() / (".hand-rename-" + std::to_string(::time(nullptr)));
                fs::rename(from, tmp, ec);
                if (!ec) fs::rename(tmp, to, ec);
                if (ec) { d.error = ec.message(); break; }
            } else if (const auto err = move_local(from, to); !err.empty()) { d.error = err; break; }
            d.title = "Renamed to " + to.filename().string();
            d.select = c.to;
            d.undo = {U::move_back, {c.to}, {c.from[0]}};
            d.undo_label = "rename";
            break;
        }
        case K::trash: {
            const auto t = proc::trash(c.from);
            d.error = t.error;
            std::vector<std::string> now, back;
            for (std::size_t i = 0; i < c.from.size() && i < t.to.size(); ++i)
                if (!t.to[i].empty()) { now.push_back(t.to[i]); back.push_back(c.from[i]); }
            if (now.empty() && !d.error.empty()) break;
            d.title = "Moved " + count_of(c.from) + " to the Trash";
            if (!now.empty()) { d.undo = {U::untrash, now, back}; d.undo_label = "move to the Trash"; }
            break;
        }
        case K::duplicate: case K::copy_into: case K::move_into: {
            const bool dup = c.kind == K::duplicate, mv = c.kind == K::move_into;
            std::vector<std::string> made, was;
            for (const auto& src : c.from) {
                const fs::path s{src};
                const fs::path dir = dup ? s.parent_path() : fs::path{c.to};
                if (!dup && (fs::path{c.to} == s || c.to.rfind(src + "/", 0) == 0)) { d.error = "a folder can't go inside itself"; continue; }
                const std::string name = s.filename().string();
                if (mv) {
                    const fs::path to = dir / name;
                    if (fs::equivalent(s.parent_path(), dir, ec)) continue;   // already there
                    if (const auto err = move_local(s, to); !err.empty()) { if (d.error.empty()) d.error = err; continue; }
                    made.push_back(to.string());
                    was.push_back(src);
                } else {
                    const fs::path to = dir / free_name(dir, name, !dup && !fs::equivalent(s.parent_path(), dir, ec));
                    if (const auto err = copy_local(s, to); !err.empty()) { if (d.error.empty()) d.error = err; continue; }
                    made.push_back(to.string());
                }
            }
            if (made.empty()) break;
            d.title = std::string{dup ? "Duplicated " : mv ? "Moved " : "Copied "} + count_of(dup || !mv ? c.from : was) +
                      (dup ? std::string{} : " into " + leaf(c.to));
            d.select = made.front();
            if (mv) { d.undo = {U::move_back, made, was}; d.undo_label = "move"; }
            else { d.undo = {U::remove, made, {}}; d.undo_label = dup ? "duplicate" : "copy"; }
            break;
        }
        case K::undo: {
            d.undoing = true;
            switch (c.undo.kind) {
                case U::none: break;
                case U::remove: {   // what was made: to the Trash, never deleted outright
                    const auto t = proc::trash(c.undo.paths);
                    d.error = t.error;
                    break;
                }
                case U::move_back: case U::untrash:
                    for (std::size_t i = 0; i < c.undo.paths.size() && i < c.undo.back.size(); ++i) {
                        fs::create_directories(fs::path{c.undo.back[i]}.parent_path(), ec);
                        if (const auto err = move_local(c.undo.paths[i], c.undo.back[i]); !err.empty() && d.error.empty()) d.error = err;
                        if (c.undo.kind == U::untrash) {   // the Trash's note on it goes with it
                            const fs::path was{c.undo.paths[i]};
                            const std::string name = was.filename().string();
                            fs::remove(was.parent_path().parent_path() / "info" / (name + ".trashinfo"), ec);   // freedesktop
                            if (name.rfind("$R", 0) == 0) fs::remove(was.parent_path() / ("$I" + name.substr(2)), ec);   // the Recycle Bin
                        }
                    }
                    if (!c.undo.back.empty()) d.select = c.undo.back.front();
                    break;
            }
            d.title = "Undid " + c.undo_label;
            break;
        }
    }
    return d;
}

// ── remote: one sh script per change ────────────────────────────────────

/// A POSIX sh helper the scripts share: the first free "name copy.ext" in $dir.
constexpr const char* kFree =
    "free() { d=$1; n=$2; keep=$3; "
    "if [ \"$keep\" = 1 ] && [ ! -e \"$d/$n\" ] && [ ! -L \"$d/$n\" ]; then printf '%s' \"$n\"; return; fi; "
    "case $n in .*.*|*.*) if [ -d \"$d/$n\" ] || [ \"${n#.}\" = \"${n#*.}\" -a \"${n#.}\" != \"$n\" ]; then s=$n; e=; else s=${n%.*}; e=.${n##*.}; fi;; "
    "*) s=$n; e=;; esac; "
    "c=\"$s copy$e\"; k=2; while [ -e \"$d/$c\" ] || [ -L \"$d/$c\" ]; do c=\"$s copy $k$e\"; k=$((k+1)); done; printf '%s' \"$c\"; }; ";

App::PaneDone remote_op(const Host& h, const HostBook& book, const PaneChange& c) {
    using K = PaneChange::Kind;
    using U = PaneUndo::Kind;
    App::PaneDone d;
    d.where = h.alias;
    const auto run = [&](const std::string& script, const std::vector<std::string>& args) {
        const proc::Result r = remote::exec_sh(h, book, script, args, {}, 120000);
        if (!r.started) return std::string{"could not reach "} + h.alias;
        if (r.timed_out) return std::string{"timed out"};
        if (r.code != 0) {
            std::string e = r.err.empty() ? r.out : r.err;
            while (!e.empty() && (e.back() == '\n' || e.back() == '\r')) e.pop_back();
            const auto nl = e.find('\n');
            return e.empty() ? "failed (" + std::to_string(r.code) + ")" : nl == std::string::npos ? e : e.substr(0, nl);
        }
        return std::string{};
    };
    const auto out_of = [&](const std::string& script, const std::vector<std::string>& args, std::string& err) {
        const proc::Result r = remote::exec_sh(h, book, script, args, {}, 120000);
        if (!r.started) err = "could not reach " + h.alias;
        else if (r.code != 0) err = r.err.empty() ? "failed" : r.err.substr(0, r.err.find('\n'));
        return r.out;
    };
    switch (c.kind) {
        case K::create: {
            const bool folder = !c.to.empty() && c.to.back() == '/';
            std::string path = c.to;
            while (path.size() > 1 && path.back() == '/') path.pop_back();
            d.error = run(folder ? "if [ -e \"$1\" ]; then echo \"$1 is already here\" >&2; exit 1; fi; mkdir -p -- \"$1\""
                                 : "if [ -e \"$1\" ]; then echo \"$1 is already here\" >&2; exit 1; fi; mkdir -p -- \"$(dirname -- \"$1\")\" && : > \"$1\"",
                          {path});
            if (!d.error.empty()) break;
            d.title = (folder ? "Made folder " : "Made ") + leaf(path);
            d.select = path;
            d.undo = {U::remove, {path}, {}};
            d.undo_label = std::string{"new "} + (folder ? "folder" : "file");
            break;
        }
        case K::rename:
            if (c.from.empty()) break;
            d.error = run("if [ -e \"$2\" ] && [ \"$1\" != \"$2\" ]; then echo \"$(basename -- \"$2\") is already there\" >&2; exit 1; fi; mv -- \"$1\" \"$2\"",
                          {c.from[0], c.to});
            if (!d.error.empty()) break;
            d.title = "Renamed to " + leaf(c.to);
            d.select = c.to;
            d.undo = {U::move_back, {c.to}, {c.from[0]}};
            d.undo_label = "rename";
            break;
        case K::trash:   // a server has no Trash: asked first (pane.cpp), then gone
            d.error = run("rm -rf -- \"$@\"", c.from);
            if (d.error.empty()) d.title = "Deleted " + count_of(c.from);
            break;
        case K::duplicate: case K::copy_into: case K::move_into: {
            const bool dup = c.kind == K::duplicate, mv = c.kind == K::move_into;
            std::vector<std::string> args;
            if (!dup) args.push_back(c.to);
            for (const auto& f : c.from) args.push_back(f);
            // prints each new path on a line; a move refuses to overwrite
            const std::string script = std::string{kFree} +
                (dup ? "for f; do d=$(dirname -- \"$f\"); n=$(free \"$d\" \"$(basename -- \"$f\")\" 0); cp -Rp -- \"$f\" \"$d/$n\" && printf '%s\\n' \"$d/$n\"; done"
                 : mv ? "t=$1; shift; for f; do n=$(basename -- \"$f\"); [ \"$(dirname -- \"$f\")\" = \"$t\" ] && continue; "
                        "if [ -e \"$t/$n\" ]; then echo \"$n is already there\" >&2; exit 1; fi; mv -- \"$f\" \"$t/$n\" && printf '%s\\n' \"$t/$n\"; done"
                      : "t=$1; shift; for f; do s=$(dirname -- \"$f\"); k=1; [ \"$s\" = \"$t\" ] && k=0; n=$(free \"$t\" \"$(basename -- \"$f\")\" $k); "
                        "cp -Rp -- \"$f\" \"$t/$n\" && printf '%s\\n' \"$t/$n\"; done");
            std::string err;
            const std::string out = out_of(script, args, err);
            d.error = err;
            std::vector<std::string> made;
            for (std::size_t i = 0, j; i < out.size(); i = j + 1) {
                j = out.find('\n', i);
                if (j == std::string::npos) j = out.size();
                if (j > i) made.push_back(out.substr(i, j - i));
            }
            if (made.empty()) break;
            d.title = std::string{dup ? "Duplicated " : mv ? "Moved " : "Copied "} + count_of(c.from) + (dup ? std::string{} : " into " + leaf(c.to));
            d.select = made.front();
            if (mv) {
                std::vector<std::string> was;
                for (const auto& m : made)
                    for (const auto& f : c.from) if (leaf(f) == leaf(m)) { was.push_back(f); break; }
                d.undo = {U::move_back, made, was};
                d.undo_label = "move";
            } else {
                d.undo = {U::remove, made, {}};
                d.undo_label = dup ? "duplicate" : "copy";
            }
            break;
        }
        case K::undo:
            d.undoing = true;
            if (c.undo.kind == U::remove) d.error = run("rm -rf -- \"$@\"", c.undo.paths);
            else if (c.undo.kind == U::move_back) {
                std::vector<std::string> args;
                for (std::size_t i = 0; i < c.undo.paths.size() && i < c.undo.back.size(); ++i) {
                    args.push_back(c.undo.paths[i]);
                    args.push_back(c.undo.back[i]);
                }
                d.error = run("while [ $# -ge 2 ]; do if [ -e \"$2\" ]; then echo \"$(basename -- \"$2\") is back already\" >&2; exit 1; fi; "
                              "mv -- \"$1\" \"$2\" || exit 1; shift 2; done", args);
                if (!c.undo.back.empty()) d.select = c.undo.back.front();
            }
            d.title = "Undid " + c.undo_label;
            break;
    }
    return d;
}

}  // namespace

void pane_change(Sink out, PaneChange c) {
    out.send(App::Msg{local_op(c)});
}

void pane_change_remote(Sink out, Host h, HostBook book, PaneChange c) {
    out.send(App::Msg{remote_op(h, book, c)});
}

/// Between machines: the clipboard's files to `to` on the other side, over
/// sftp (get from a host into a local folder, put local files onto one).
void pane_transfer(Sink out, std::optional<Host> from_host, std::optional<Host> to_host, HostBook book,
                   std::vector<std::string> paths, std::string to, bool move) {
    App::PaneDone d;
    d.where = to_host ? to_host->alias : std::string{};
    if (from_host && !to_host) d.error = sftp::get(*from_host, book, paths, to);
    else if (!from_host && to_host) d.error = sftp::put(*to_host, book, paths, to);
    else d.error = "copy between two remote hosts by way of this machine: paste here first";
    if (d.error.empty()) {
        d.title = std::string{move ? "Moved " : "Copied "} + count_of(paths) + " to " + (to_host ? to_host->alias + ":" : std::string{}) + leaf(to);
        std::vector<std::string> made;
        for (const auto& p : paths) made.push_back(join(to, leaf(p)));
        d.select = made.empty() ? std::string{} : made.front();
        d.undo = {PaneUndo::Kind::remove, made, {}};
        d.undo_label = "copy";
        if (move && from_host) {   // the move's second half: the originals go
            const proc::Result r = remote::exec_sh(*from_host, book, "rm -rf -- \"$@\"", paths, {}, 120000);
            if (r.code != 0) d.error = "copied, but the originals stayed: " + r.err.substr(0, r.err.find('\n'));
            d.undo = {};   // moved off a host: taking it back is a copy the other way, not a rename
        } else if (move) {
            std::error_code ec;
            for (const auto& p : paths) fs::remove_all(p, ec);
            d.undo = {};
        }
    }
    (void)parent_of;
    out.send(App::Msg{std::move(d)});
}

}  // namespace hand::fx

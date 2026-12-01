// hand::fx — sftp: list a remote folder, download, upload. Tasks: a slow
// link never stalls a frame.

#include "fx.hpp"

#include <hand/core/proc.hpp>
#include <hand/ssh/remote.hpp>
#include <hand/ssh/sftp.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>

#include <mayag/widget/file_pane.hpp>

namespace hand::fx {

namespace {
/// A remote folder as the pane shows it -- entries, their mtimes (the age
/// column, sorting by date) and git's marks -- in ONE request over the shared
/// channel: ls, then a stat of each name, then git status, split by marker
/// lines. Hosts without GNU or BSD stat, or without git, just give fewer
/// columns; a host whose shell can't be used falls back to sftp's listing.
sftp::Listing list_rich(const Host& h, const HostBook& book, const std::string& dir, bool git, std::vector<mayag::dsl::FileEntry>& out) {
    const std::string script = std::string{
        "cd \"${1:-.}\" 2>/dev/null || { echo 'No such file or directory' >&2; exit 2; }; "
        "printf 'Remote working directory: %s\\n' \"$(pwd)\"; LC_ALL=C ls -la; echo '\x01mtimes'; "
        "for f in .* *; do [ -e \"$f\" ] || [ -L \"$f\" ] || continue; m=$(stat -c %Y -- \"$f\" 2>/dev/null || stat -f %m -- \"$f\" 2>/dev/null) && printf '%s\\t%s\\n' \"$m\" \"$f\"; done; "} +
        (git ? "echo '\x01git'; p=$(git rev-parse --show-prefix 2>/dev/null) && { printf '%s\\n' \"$p\"; git --no-optional-locks status --porcelain=v1 -z --untracked-files=normal -- . 2>/dev/null; }" : "");
    const proc::Result r = remote::exec_sh(h, book, script, {dir}, {}, 20000);
    // ssh itself failed (255: no login, no route): sftp would fail the same way, only vaguer
    if (r.started && !r.timed_out && r.code == 255) return sftp::Listing{dir, {}, remote::explain(r.err, r.code)};
    if (!r.started || r.timed_out || (r.code != 0 && r.code != 2)) return sftp::list(h, book, dir);   // no usable shell: sftp
    if (r.code == 2) return sftp::Listing{dir, {}, "No such file or directory"};
    const std::size_t mt = r.out.find("\x01mtimes\n"), gt = r.out.find("\x01git\n");
    sftp::Listing l = sftp::parse_listing(std::string_view{r.out}.substr(0, mt));
    std::map<std::string, std::int64_t> times;
    if (mt != std::string::npos) {
        const std::string_view block = std::string_view{r.out}.substr(mt + 8, gt == std::string::npos ? std::string::npos : gt - mt - 8);
        for (std::size_t a = 0; a < block.size();) {
            const std::size_t e = block.find('\n', a), tab = block.find('\t', a);
            if (tab != std::string::npos && tab < e) times[std::string{block.substr(tab + 1, e - tab - 1)}] = std::atoll(std::string{block.substr(a, tab - a)}.c_str());
            a = e == std::string::npos ? block.size() : e + 1;
        }
    }
    for (const auto& e : l.entries) {
        mayag::dsl::FileEntry f;
        f.name = e.name; f.dir = e.dir; f.link = e.link; f.size = e.size; f.when = e.when; f.target = e.target;
        if (const auto it = times.find(e.name); it != times.end()) f.mtime = it->second;
        out.push_back(std::move(f));
    }
    if (gt != std::string::npos) {
        const std::string g = r.out.substr(gt + 5);
        const std::size_t nl = g.find('\n');
        if (nl != std::string::npos) apply_git_marks(g.substr(0, nl), g.substr(nl + 1), out);
    }
    return l;
}
}  // namespace

namespace remote_ops {
App::PaneChildren list_pane(const Host& h, const HostBook& book, const std::string& dir, bool git) {
    std::vector<mayag::dsl::FileEntry> es;
    const auto l = list_rich(h, book, dir, git, es);
    if (es.empty())   // the sftp fallback: its entries, no extras
        for (const auto& e : l.entries) {
            mayag::dsl::FileEntry f;
            f.name = e.name; f.dir = e.dir; f.link = e.link; f.size = e.size; f.when = e.when; f.target = e.target;
            es.push_back(std::move(f));
        }
    return App::PaneChildren{l.path.empty() ? dir : l.path, std::move(es), l.error};
}
}  // namespace remote_ops

void list_remote_pane(Sink out, std::uint64_t token, Host h, HostBook book, std::string dir, bool quiet, bool git) {
    auto l = remote_ops::list_pane(h, book, dir, git);
    App::PaneListed r{token, std::move(l.path), std::move(l.entries), std::move(l.error), quiet ? App::Notice::quiet : App::Notice::loud};
    out.send(App::Msg{std::move(r)});
}

void list_children_remote(Sink out, Host h, HostBook book, std::string dir, bool git) {
    auto r = remote_ops::list_pane(h, book, dir, git);
    r.path = dir;   // the tree knows it by the name it asked with
    out.send(App::Msg{std::move(r)});
}

namespace remote_ops {
App::PanePreview preview(const Host& h, const HostBook& book, const std::string& path, int lines) {
    // one request: a folder's names (its first 200), or a file's size and
    // first 16 KB -- the same preview a local file gets
    const auto x = remote::exec_sh(h, book,
        "f=$1; if [ -d \"$f\" ]; then echo D; cd \"$f\" 2>/dev/null && LC_ALL=C ls -1Ap | head -200; "
        "elif [ -r \"$f\" ]; then echo F; wc -c < \"$f\"; head -c 16384 \"$f\"; else exit 2; fi", {path}, {}, 10000);
    std::optional<mayag::dsl::FilePreview> pv;
    if (x.started && x.code == 0 && x.out.size() >= 2) {
        mayag::dsl::FilePreview p;
        const auto slash = path.find_last_of('/');
        p.name = slash == std::string::npos ? path : path.substr(slash + 1);
        if (x.out[0] == 'D') {
            int n = 0;
            for (std::size_t a = 2; a < x.out.size();) {
                const std::size_t e = x.out.find('\n', a);
                std::string l = x.out.substr(a, e == std::string::npos ? std::string::npos : e - a);
                a = e == std::string::npos ? x.out.size() : e + 1;
                if (l.empty()) continue;
                ++n;
                if (static_cast<int>(p.lines.size()) < lines) p.lines.push_back(std::move(l));
            }
            p.note = n == 1 ? "1 item" : std::to_string(n) + " items";
            p.listing = true;
        } else {
            const std::size_t nl = x.out.find('\n', 2);
            const std::uint64_t size = std::strtoull(x.out.c_str() + 2, nullptr, 10);
            text_preview(p, nl == std::string::npos ? std::string{} : x.out.substr(nl + 1), size, lines);
        }
        pv = std::move(p);
    }
    return App::PanePreview{path, std::move(pv)};
}
}  // namespace remote_ops

void preview_remote(Sink out, Host h, HostBook book, std::string path, int lines) {
    out.send(App::Msg{remote_ops::preview(h, book, path, lines)});
}

void list_remote_files(Sink out, Host h, HostBook book, std::string dir) {
    const auto l = sftp::list(h, book, dir);
    App::FilesListed r{h.alias, l.path.empty() ? dir : l.path, {}, l.error};
    for (const auto& e : l.entries) r.entries.push_back({e.name, e.when, e.target, e.dir, e.link, e.size});
    out.send(App::Msg{std::move(r)});
}

void download(Sink out, Host h, HostBook book, std::string remote, std::string name) {
    const std::string dir = proc::downloads_dir();
    const std::string err = sftp::get(h, book, {remote}, dir);
    out.send(App::Msg{App::FilesDone{h.alias, "", "Downloaded " + name, err, dir + "/" + name}});
}

void open_remote_external(Sink out, Host h, HostBook book, std::string remote_path) {
    // a remote file only its app can show (an image, a PDF): fetched into a
    // per-host cache folder, then opened like a local one
    std::error_code ec;
    const auto base = std::filesystem::temp_directory_path(ec) / "hand-remote" / h.alias;
    std::filesystem::create_directories(base, ec);
    const std::string name = remote_path.substr(remote_path.find_last_of('/') + 1);
    const std::string err = sftp::get(h, book, {remote_path}, base.string());
    if (err.empty()) open_path((base / name).string());
    else out.send(App::Msg{App::FilesDone{h.alias, "", "", err, ""}});
}

void upload(Sink out, Host h, HostBook book, std::string dir, std::vector<std::string> files) {
    const std::string err = sftp::put(h, book, files, dir);
    out.send(App::Msg{App::FilesDone{h.alias, dir, "Uploaded " + std::to_string(files.size()) + (files.size() == 1 ? " file" : " files"), err, ""}});
}

void warm_remote(Sink, Host h, HostBook book) {
    // ahead of need: the shared connection, then one kept-open channel, so the
    // first listing or file read after a tab reaches a host costs a round
    // trip, not a login. Silent: a failure here is reported by the action itself.
    if (remote::warm(h, book).empty()) (void)remote::warm_channel(h, book);
}

void login_check(Sink out, Host h, HostBook book) {
    out.send(App::Msg{App::PaneLogin{h.alias, remote::shared_up(h, book), true}});
}

App::LinkProbed probe_link_now(const Host& h, const HostBook& book) {
    // Bring the shared connection up (a no-op when it is), then time one
    // request over the kept-open channel: the round trip every file action
    // will cost. A host that refuses says why, in ssh's own terms.
    App::LinkProbed r{.alias = h.alias};
    if (const std::string why = remote::warm(h, book); !why.empty()) {
        r.error = why;
        return r;
    }
    (void)remote::exec(h, book, "true", {}, 10000);   // the channel itself, outside the timing
    const auto t0 = proc::Clock::now();
    const auto x = remote::exec(h, book, "true", {}, 10000);
    if (x.started && x.code == 0) {
        r.up = true;
        r.rtt_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(proc::Clock::now() - t0).count());
    } else {
        r.error = x.timed_out ? "timed out" : remote::explain(x.err, x.code);
    }
    return r;
}

void probe_link(Sink out, Host h, HostBook book) { out.send(App::Msg{probe_link_now(h, book)}); }

}  // namespace hand::fx

// hand::App — files open in tabs: the editor.
//
//   OpenFile ─▶ a tab with a FileDoc (or the tab already showing that file)
//              ─▶ fx::read_file ─▶ FileLoaded ─▶ text_editor_ops::open
//   EditorOp ─▶ the editor's state (mayag text_editor), then what it asked:
//              save ─▶ fx::write_file ─▶ FileSaved   copy ─▶ the clipboard
//              paste ─▶ ReadClipboard ─▶ EditorPasted
//
// A file tab has no pty and never gets one (drain skips it: no launch). The
// keyboard goes to the editor whole -- only the window's own chords (tabs,
// settings, the file pane) are taken first, in input_keys.cpp.

#include "detail.hpp"
#include "fx/fx.hpp"

#include <mayag/widget/text_editor.hpp>
#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <utility>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

void detail::editor_settings(const Config& c, TextEditorState& st) {
    st.ed.soft_wrap = c.editor_wrap;
    st.ed.auto_pairs = c.editor_auto_pairs;
    st.ed.auto_indent = c.editor_auto_indent;
    st.comp_auto = c.editor_completion;
    if (!c.editor_completion) st.comp_open = false;
    // indentation: "auto" is what the file already does (read from its lines)
    if (c.editor_tab_size == 0 || c.editor_indent == 0) text_editor_ops::detect_indent(st.ed);
    if (c.editor_tab_size > 0) st.ed.tab_width = c.editor_tab_size;
    if (c.editor_indent > 0) st.ed.soft_tabs = c.editor_indent == 1;
}

bool detail::autosave_due(const FileDoc& f) {
    // never over a file changed on disk meanwhile: whose edit wins is the person's call
    return !f.loading && f.error.empty() && !f.saving && !f.st.disk_changed && f.st.ed.dirty();
}

void detail::autosave_leaving(Model& m) {
    if (auto& f = m.tab().file; f && m.cfg.editor_autosave == 1 && autosave_due(*f)) f->save_on_leave = true;
}

namespace {

/// The file tab with this id, if it still exists.
FileDoc* doc_of(Model& m, SessionId sid) {
    const auto i = m.tabs.find(sid);
    if (!i || !m.at(*i).file) return nullptr;
    return &*m.at(*i).file;
}

/// The effects that touch a file, on whichever machine it lives.
App::Cmd read_doc(const Model& m, SessionId sid, const FileDoc& d, bool reload) {
    if (d.host) return reload ? App::Cmd::task(fx::reread_remote_file, sid, *d.host, m.ssh.book, d.path)
                              : App::Cmd::task(fx::read_remote_file, sid, *d.host, m.ssh.book, d.path);
    return reload ? App::Cmd::task(fx::reread_file, sid, d.path) : App::Cmd::task(fx::read_file, sid, d.path);
}
/// The gutter's base: the file as git last committed it.
App::Cmd read_base(const Model& m, SessionId sid, const FileDoc& d) {
    if (m.cfg.demo) return {};
    if (d.host) return App::Cmd::task(fx::base_remote_file, sid, *d.host, m.ssh.book, d.path);
    return App::Cmd::task(fx::base_file, sid, d.path);
}

/// Where ⌘P and ⌘⇧F look: the folder of the terminal the front tab takes
/// its place from, on that terminal's machine. An
/// editor tab searches where its shell is, not its file's folder; a file
/// with no terminal behind it, beside itself.
struct Site { std::optional<Host> host; std::string dir; };
Site where_now(const Model& m) {
    const Session* t = terminal_of(m, m.tab());
    if (!t) {
        if (const auto& f = m.tab().file) {
            const auto s = f->path.find_last_of('/');
            return {f->host, s == std::string::npos ? std::string{"."} : f->path.substr(0, std::max<std::size_t>(s, 1))};
        }
        return {std::nullopt, m.env.cwd};
    }
    const Session& se = *t;
    if (const auto& r = remote_of(se); r && !se.link.dropped) {
        const Host h = m.ssh.book.find(r->alias) ? *m.ssh.book.find(r->alias) : *r;
        // the remote shell's OSC 7 names its directory; else its login dir
        std::string dir = se.term ? se.term->cwd() : std::string{};
        const std::string ch = se.term ? se.term->cwd_host() : std::string{};
        if (dir.empty() || ch.empty() || ch == "localhost" || ch == m.env.host_name) dir = ".";
        return {h, dir};
    }
    std::string dir = se.term ? se.term->cwd() : std::string{};
    return {std::nullopt, dir.empty() ? m.env.cwd : dir};
}

/// A file's name for its tab, and with the host for a remote one.
std::string shown_name(const std::string& path, const std::optional<Host>& h) {
    const auto s = path.find_last_of("/\\");
    const std::string n = s == std::string::npos ? path : path.substr(s + 1);
    return h ? n + " \u2014 " + h->alias : n;
}

std::string name_of(const std::string& path) {
    const auto s = path.find_last_of("/\\");
    return s == std::string::npos ? path : path.substr(s + 1);
}

}  // namespace

App::Cmd App::update(Model& m, OpenFile o) {
    if (o.path.empty()) return {};
    const std::optional<editor::Range> jump = o.line < 0 ? std::nullopt
        : std::optional{editor::Range{{o.line, o.col}, {o.line, o.col + o.len}}};
    // already open: that tab
    for (std::size_t i = 0; i < m.tab_count(); ++i)
        if (m.at(i).file && m.at(i).file->path == o.path &&
            (m.at(i).file->host ? m.at(i).file->host->alias : std::string{}) == (o.host ? o.host->alias : std::string{})) {
            if (Session* t = terminal_of(m, m.tab()); t && !m.tab().file) { m.at(i).file->from = t->sid; t->last_file = m.at(i).sid; }
            activate(m, i);
            m.pane.ui.focused = false;
            if (jump) {
                if (m.at(i).file->loading) m.at(i).file->jump = jump;
                else text_editor_ops::jump_to(m.at(i).file->st, *jump);
            }
            return Cmd::batch(SetTitle{name_of(o.path)}, pane_sync(m));
        }
    Session se;
    se.sid = m.session_ids.next();
    se.opened_at = m.time;
    // a file tab's Term is a 2x1 blank: nothing draws it, but every query on
    // "the active tab's screen" still has a screen to ask
    se.term = std::make_shared<Term>(2, 1, m.palette, 0, m.env.entropy ^ se.sid.get());
    se.title = name_of(o.path);
    se.file = FileDoc{.path = o.path, .host = o.host};
    se.file->jump = jump;
    const SessionId sid = se.sid;
    // every editor tab belongs to a terminal: the one
    // the front tab takes its place from; ctrl+` goes back and forth
    if (Session* t = terminal_of(m, m.tab())) { se.file->from = t->sid; t->last_file = sid; }
    const bool first_split = m.tab_count() == 1 && !m.cfg.strip_always();
    const std::size_t at = m.tabs.insert(m.active() + 1, std::move(se));   // beside the tab it came from
    m.strip.switch_dir = 1;
    activate(m, at);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    if (first_split && !m.cfg.motion) m.strip.t = 1.0f;
    m.pane.ui.focused = false;   // the editor has the keyboard
    fit(m);
    if (o.host) {   // read before on this host: show it now, and let one stat say if it still is
        const auto key = RemoteFileCache::key(*o.host, o.path);
        if (const auto* e = m.remote_files.find(key)) {
            FileDoc& d = *m.tab().file;
            d.loading = false;
            d.st = text_editor_ops::open(*e->text, o.path);
            editor_settings(m.cfg, d.st);
            d.disk_mtime = e->mtime;
            if (d.jump) text_editor_ops::jump_to(d.st, *std::exchange(d.jump, std::nullopt));
            m.remote_files.put(key, e->mtime, e->text);   // most recently used
            if (m.cfg.demo) return SetTitle{name_of(o.path)};
            return Cmd::batch(Cmd::task(fx::stat_remote_file, sid, *o.host, m.ssh.book, o.path), Cmd{SetTitle{shown_name(o.path, o.host)}});
        }
    }
    if (m.cfg.demo) return Cmd::batch(SetTitle{name_of(o.path)}, pane_sync(m));
    return Cmd::batch(read_doc(m, sid, *m.tab().file, false), Cmd{SetTitle{shown_name(o.path, o.host)}}, pane_sync(m));
}

App::Cmd App::update(Model& m, FileLoaded l) {
    FileDoc* d = doc_of(m, l.sid);
    if (d == nullptr) return {};   // closed while it was read
    if (d->host && l.error.empty() && !l.binary)   // what reopening it shows at once
        m.remote_files.put(RemoteFileCache::key(*d->host, d->path), l.mtime, std::make_shared<const std::string>(l.text));
    if (l.reload) {   // the file changed on disk, or "reload from disk"
        if (!l.error.empty()) return {};
        d->disk_mtime = l.mtime;
        text_editor_ops::disk_text(d->st, l.text);
        m.toast.card = Toast{.title = "reloaded", .body = name_of(d->path) + " changed on disk", .kind = Toast::Kind::info};
        ++m.toast.serial;
        return read_base(m, l.sid, *d);   // a checkout, a commit: what HEAD has may have moved too
    }
    d->loading = false;
    if (l.binary) {
        // not text: its own app opens it (Preview, an image viewer), and the
        // tab that was waiting for it goes away
        const auto i = m.tabs.find(l.sid);
        std::vector<Cmd> cmds;
        if (!m.cfg.demo) {
            if (d->host) cmds.push_back(Cmd::task(fx::open_remote_external, *d->host, m.ssh.book, l.path));   // fetched, then its app
            else cmds.push_back(Cmd::run(fx::open_path, l.path));
        }
        if (i) cmds.push_back(update(m, CloseTab{TabIndex{*i}, Confirm::given}));
        return Cmd::batch(std::move(cmds));
    }
    if (!l.error.empty()) {
        d->error = l.error;
        return {};
    }
    d->st = text_editor_ops::open(l.text, l.path);
    editor_settings(m.cfg, d->st);
    d->disk_mtime = l.mtime;
    // until git answers (or when it is not git's): changes since it was opened
    {
        auto lines = mayag::editor::split_lines(l.text);
        d->st.base = std::make_shared<const std::vector<std::string>>(std::move(lines));
    }
    if (d->jump) text_editor_ops::jump_to(d->st, *std::exchange(d->jump, std::nullopt));
    return read_base(m, l.sid, *d);
}

App::Cmd App::update(Model& m, EditorOp e) {
    Session& se = m.tab();
    if (!se.file || se.file->loading || !se.file->error.empty()) return {};
    const std::uint64_t v0 = se.file->st.ed.version();
    e.op(se.file->st);
    if (se.file->st.ed.version() != v0) se.file->edited_at = m.time;   // editor.autosave counts from here
    if (!m.cfg.motion) (void)text_editor_ops::step(se.file->st, 0.0, false);   // no motion: everything snaps
    wake_blink(m);   // a keystroke shows the caret, as in the terminal
    return editor_actions(m);
}

App::Cmd App::editor_actions(Model& m) {
    Session& se = m.tab();
    if (!se.file) return {};
    std::vector<Cmd> cmds;
    for (auto& a : std::exchange(se.file->st.out, {})) {
        switch (a.kind) {
            case TextEditorAction::Kind::save:
                cmds.push_back(save_file(m, m.active()));
                break;
            case TextEditorAction::Kind::copy:
                cmds.push_back(WriteClipboard{std::move(a.text)});
                break;
            case TextEditorAction::Kind::paste: {
                const SessionId sid = se.sid;
                cmds.push_back(ReadClipboard<Msg>{[sid](std::string s) -> Msg { return EditorPasted{sid, std::move(s)}; }});
                break;
            }
            case TextEditorAction::Kind::reload:
                if (!m.cfg.demo) cmds.push_back(read_doc(m, se.sid, *se.file, true));
                break;
        }
    }
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::save_file(Model& m, std::size_t i) {
    if (i >= m.tab_count() || !m.at(i).file) return {};
    FileDoc& d = *m.at(i).file;
    if (d.loading || !d.error.empty()) return {};   // nothing was opened: nothing to write over the file
    // one write per file at a time: two in flight raced on the same temp file
    // (over the channel both start within a millisecond). The newest text is
    // written as soon as this one lands.
    if (d.saving && !m.cfg.demo) { d.save_again = true; return {}; }
    // editor.trim_trailing / editor.final_newline: tidied in the buffer (one
    // undo step), so what is on screen is what is written
    (void)text_editor_ops::tidy_for_save(d.st, m.cfg.editor_trim, m.cfg.editor_final_newline);
    const std::uint64_t point = d.st.ed.save_point();
    d.saving = point;
    d.save_error.clear();
    if (m.cfg.demo) {   // shots and the self-test never write: the save simply lands
        return update(m, FileSaved{m.at(i).sid, point, {}});
    }
    if (d.host) return Cmd::task(fx::write_remote_file, m.at(i).sid, *d.host, m.ssh.book, d.path, text_editor_ops::file_text(d.st), point);
    return Cmd::task(fx::write_file, m.at(i).sid, d.path, text_editor_ops::file_text(d.st), point);
}

App::Cmd App::update(Model& m, FileSaved s) {
    FileDoc* d = doc_of(m, s.sid);
    if (d == nullptr) return {};
    if (d->saving == s.point) d->saving.reset();
    if (std::exchange(d->save_again, false) && !d->saving) {   // saved again meanwhile: write the newest text now
        if (s.error.empty()) { text_editor_ops::saved(d->st, s.point); d->disk_mtime = s.mtime; }
        if (const auto i = m.tabs.find(s.sid)) return save_file(m, *i);
    }
    if (!s.error.empty()) {
        d->save_error = s.error;   // the text is still here: a toast and the status line, never a dead tab
        d->close_after_save = false;
        m.toast.card = Toast{.title = "not saved", .body = name_of(d->path) + ": " + s.error, .kind = Toast::Kind::error};
        ++m.toast.serial;
        return {};
    }
    text_editor_ops::saved(d->st, s.point);
    d->disk_mtime = s.mtime;   // our own write: not an outside change
    d->st.disk_changed = false;
    if (d->close_after_save && !d->st.ed.dirty()) {
        d->close_after_save = false;
        if (const auto i = m.tabs.find(s.sid)) return update(m, CloseTab{TabIndex{*i}, Confirm::given});
    }
    return {};
}

App::Cmd App::update(Model& m, EditorPasted p) {
    FileDoc* d = doc_of(m, p.sid);
    if (d == nullptr || p.text.empty()) return {};
    text_editor_ops::paste(d->st, p.text);
    return {};
}

// ── the file on disk ───────────────────────────────────────────────────────

App::Cmd App::update(Model& m, WarmSyntax) {
    // One background slice: ~2k lines, ~1 ms -- small enough that a key landing
    // on one waits no longer than a frame stage. A cold 100k-line file is warm
    // ~0.5 s after it opens, so a jump to its end draws in a frame instead of
    // lexing the whole file in that frame (a 50 ms freeze).
    if (const Session& se = m.tab(); se.file && !se.file->loading) (void)se.file->st.ed.warm_syntax(2000);
    return {};
}

App::Cmd App::update(Model& m, AutoSave) {
    if (m.cfg.editor_autosave == 0) return {};
    std::vector<Cmd> cmds;
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        auto& f = m.at(i).file;
        if (!f) continue;
        const bool idle = m.cfg.editor_autosave == 2 && f->edited_at && m.time - *f->edited_at >= 1.0;   // a second after typing stopped
        const bool left = m.cfg.editor_autosave == 1 && f->save_on_leave;                                     // it went to the back
        f->save_on_leave = false;
        if ((idle || left) && autosave_due(*f)) cmds.push_back(save_file(m, i));
    }
    return Cmd::batch(std::move(cmds));
}

App::Cmd App::update(Model& m, FileWatch) {
    const Session& se = m.tab();
    if (!se.file || se.file->loading || !se.file->error.empty() || se.file->saving || m.cfg.demo) return {};
    if (se.file->host) return Cmd::task(fx::stat_remote_file, se.sid, *se.file->host, m.ssh.book, se.file->path);
    return Cmd::task(fx::stat_file, se.sid, se.file->path);
}

App::Cmd App::update(Model& m, FileStat s) {
    FileDoc* d = doc_of(m, s.sid);
    if (d == nullptr || d->saving || s.mtime == 0 || s.mtime == d->disk_mtime) return {};
    // changed by someone else. Unedited: just take it. Edited: say so and
    // keep the edits until the user chooses (the banner's "reload").
    if (!d->st.ed.dirty()) return read_doc(m, s.sid, *d, true);
    d->disk_mtime = s.mtime;   // asked once per change, not every poll
    d->st.disk_changed = true;
    return {};
}

App::Cmd App::update(Model& m, FileBase b) {
    FileDoc* d = doc_of(m, b.sid);
    if (d == nullptr || d->path != b.path || !b.tracked) return {};   // not git's: keep "since it was opened"
    auto lines = mayag::editor::split_lines(b.text);
    d->st.base = std::make_shared<const std::vector<std::string>>(std::move(lines));
    return {};
}

// ── ⌘P: the project's files ────────────────────────────────────────────────

namespace {
/// The files, ranked against the query: (index into files, hits). An empty
/// query keeps git's order. The view, the key handler and a click each ask
/// for it, so the answer is kept (a memo on the model, like the file pane's
/// order) until the list or the query changes.
///
/// Every match is ranked -- it once stopped at the first 4000, so on a big
/// project the best file for a short query could be missing -- and typing
/// costs what the query still matches: a query extending an earlier one can
/// only match what that one did (each memo keeps all its matches and the
/// memo it narrowed), and backspace finds the earlier answer kept. Scores
/// come without hit lists; only the 200 rows shown are matched in full.
const std::vector<std::pair<int, FuzzyMatch>>& quick_ranked(const Model& m) {
    const auto& q = m.quick.q.text;
    const auto& cur = m.quick.ranked;
    if (cur && cur->files == m.quick.files && cur->q == q) return cur->rows;
    std::shared_ptr<const QuickRanked> from;   // the longest kept query q extends
    if (cur && cur->files == m.quick.files)
        for (auto p = cur; p; p = p->parent)
            if (q.starts_with(p->q) && (!from || p->q.size() > from->q.size())) from = p;
    if (from && from->q == q) { m.quick.ranked = from; return from->rows; }
    auto memo = std::make_shared<QuickRanked>();
    memo->files = m.quick.files;
    memo->q = q;
    memo->parent = from;
    const auto& files = *m.quick.files;
    struct Scored { int score, i; };
    std::vector<Scored> scored;
    const auto consider = [&](int i) {
        const auto& f = files[static_cast<std::size_t>(i)];
        // the file NAME matching counts more than its folders
        const auto slash = f.find_last_of('/');
        const std::size_t name_at = slash == std::string::npos ? 0 : slash + 1;
        int bonus = 0;
        const auto s = fuzzy_score(q, f, [&](std::uint16_t p) { bonus += p >= name_at ? 2 : 0; });
        if (!s) return;
        memo->all.push_back(i);
        scored.push_back({*s + bonus - static_cast<int>(f.size() / 16), i});   // shorter paths win ties
    };
    if (from) {
        memo->all.reserve(from->all.size());
        for (const int i : from->all) consider(i);
    } else {
        memo->all.reserve(files.size());
        for (std::size_t i = 0; i < files.size(); ++i) consider(static_cast<int>(i));
    }
    const std::size_t keep = std::min<std::size_t>(scored.size(), 200);
    if (!q.empty())   // best first; ties keep the list's (git's) order
        std::partial_sort(scored.begin(), scored.begin() + static_cast<std::ptrdiff_t>(keep), scored.end(),
                          [](const Scored& a, const Scored& b) { return a.score != b.score ? a.score > b.score : a.i < b.i; });
    memo->rows.reserve(keep);
    for (std::size_t k = 0; k < keep; ++k) {
        auto fm = fuzzy_match(q, files[static_cast<std::size_t>(scored[k].i)]);
        fm.score = scored[k].score;
        memo->rows.emplace_back(scored[k].i, std::move(fm));
    }
    m.quick.ranked = std::move(memo);
    return m.quick.ranked->rows;
}
/// Where ⌘P starts: the front tab's folder (list_project climbs to its repo's top).
}  // namespace

App::Cmd App::update(Model& m, QuickOpen) {
    if (m.quick.open) { m.quick.open = false; return {}; }
    m.quick.open = true;
    m.search_all.open = false;
    m.quick.q.set({});
    m.quick.sel = 0;
    const Site w = where_now(m);
    const std::string alias = w.host ? w.host->alias : std::string{};
    const bool same_machine = alias == (m.quick.host ? m.quick.host->alias : std::string{});
    if (!m.quick.files->empty() && same_machine && (w.dir == m.quick.root || w.dir.rfind(m.quick.root + "/", 0) == 0))
        return {};   // still inside the listed project
    m.quick.loading = true;
    m.quick.files = std::make_shared<const std::vector<std::string>>();
    m.quick.host = w.host;
    m.quick.root = w.dir;
    if (m.cfg.demo) return {};
    if (w.host) return Cmd::task(fx::list_remote_project, *w.host, m.ssh.book, w.dir);
    return Cmd::task(fx::list_project, w.dir);
}

App::Cmd App::update(Model& m, QuickListed l) {
    m.quick.loading = false;
    m.quick.root = l.root;   // the shell's folder, resolved: paths are relative to it
    m.quick.files = std::make_shared<const std::vector<std::string>>(std::move(l.files));
    m.quick.truncated = l.truncated;
    return {};
}

App::Cmd App::update(Model& m, QuickKey k) {
    if (!m.quick.open) return {};
    const int n = static_cast<int>(quick_ranked(m).size());
    const auto in = picker_key(m.quick.q, k.key, k.mods, m.quick.sel, n);
    if (in.act == PickerIntent::Act::close) { m.quick.open = false; return {}; }
    if (in.act == PickerIntent::Act::choose) return update(m, QuickPick{in.index});
    return {};
}

App::Cmd App::update(Model& m, QuickText t) {
    if (!m.quick.open) return {};
    m.quick.q.insert(t.text);
    m.quick.sel = 0;
    return {};
}

App::Cmd App::update(Model& m, QuickPick p) {
    const auto& r = quick_ranked(m);
    if (p.index < 0 || p.index >= static_cast<int>(r.size())) { m.quick.open = false; return {}; }
    const std::string rel = (*m.quick.files)[static_cast<std::size_t>(r[static_cast<std::size_t>(p.index)].first)];
    m.quick.open = false;
    return update(m, OpenFile{.path = m.quick.root + "/" + rel, .host = m.quick.host});
}

const std::vector<std::pair<int, FuzzyMatch>>& quick_open_ranked(const Model& m) { return quick_ranked(m); }

// ── ⌘⇧F: text across the project ───────────────────────────────────────────

namespace {
/// Ask for the current query (a 2+ character one); older answers are dropped by token.
App::Cmd search_now(Model& m) {
    auto& s = m.search_all;
    s.sel = 0;
    ++s.token;
    if (s.q.text.size() < 2) { s.hits.clear(); s.searching = false; s.error.clear(); s.truncated = false; return {}; }
    s.searching = true;
    const Site w = where_now(m);
    s.host = w.host;
    if (m.cfg.demo) return {};
    if (w.host) return App::Cmd::task(fx::search_remote_project, s.token, *w.host, m.ssh.book, w.dir, s.q.text);
    return App::Cmd::task(fx::search_project, s.token, w.dir, s.q.text);
}
}  // namespace

App::Cmd App::update(Model& m, SearchAll) {
    auto& s = m.search_all;
    if (s.open) { s.open = false; return {}; }
    s.open = true;
    m.quick.open = false;
    // the selection in the front editor (one line of it) is the natural query
    if (m.tab().file && !m.tab().file->loading) {
        const auto& ed = m.tab().file->st.ed;
        const auto& p = ed.primary_sel();
        if (!p.empty() && p.start().line == p.end().line) s.q.set(ed.text_in(p.range()));
    }
    s.q.select_all();   // typing replaces the last search; enter re-runs it
    return search_now(m);
}

App::Cmd App::update(Model& m, SearchAllKey k) {
    auto& s = m.search_all;
    if (!s.open) return {};
    const std::string before = s.q.text;
    const auto in = picker_key(s.q, k.key, k.mods, s.sel, static_cast<int>(s.hits.size()));
    if (in.act == PickerIntent::Act::close) { s.open = false; return {}; }
    if (in.act == PickerIntent::Act::choose) return update(m, SearchAllPick{in.index});
    return s.q.text != before ? search_now(m) : Cmd{};
}

App::Cmd App::update(Model& m, SearchAllText t) {
    auto& s = m.search_all;
    if (!s.open) return {};
    s.q.insert(t.text);
    return search_now(m);
}

App::Cmd App::update(Model& m, SearchAllDone d) {
    auto& s = m.search_all;
    if (d.token != s.token) return {};   // an older query's answer
    s.searching = false;
    s.root = std::move(d.root);
    s.hits = std::move(d.hits);
    s.truncated = d.truncated;
    s.error = std::move(d.error);
    s.sel = std::min(s.sel, std::max(static_cast<int>(s.hits.size()) - 1, 0));
    return {};
}

App::Cmd App::update(Model& m, SearchAllPick p) {
    auto& s = m.search_all;
    if (p.index < 0 || p.index >= static_cast<int>(s.hits.size())) return {};
    const SearchHit h = s.hits[static_cast<std::size_t>(p.index)];
    s.open = false;
    return update(m, OpenFile{s.root + "/" + h.file, h.line, h.col, h.len, s.host});
}

}  // namespace hand

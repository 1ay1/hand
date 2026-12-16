// hand::cli::checks — a file from the pane opens in a tab, in the editor.
//
// Through the real input layer: the pane's open action makes an editor tab
// beside the shell; keys type into the file (and never reach a pty); ⌘ /
// ctrl chords are the editor's (find, save) while the window keeps its own
// (switching tabs); closing with unsaved edits asks, and "save" closes it
// once the write lands. (The self-test runs as the demo: the read is fed as
// the FileLoaded a real read sends, and saves land without touching disk.)

#include "suites.hpp"

#include <hand/app.hpp>

#include "../../app/detail.hpp"   // quick_open_ranked

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace hand::cli::checks {

using namespace mayag;
using namespace mayag::dsl;

namespace {
// The editor's chords, in the keymap this pass presses them in: ⌘ on the
// Mac's, ctrl on the PC's. The suite runs both on every machine -- one
// implementation, checked for each convention, wherever it builds.
Keymap g_km = native_keymap();
Mods primary(bool shift = false) { return Mods::cmd(shift, g_km); }
Mods with(Mods m) { m.keymap = g_km; return m; }

void editor_in(Runtime& rt, Check& ok);
}  // namespace

void editor(Runtime& rt, Vec2, Check& ok) {
    // the suites before may leave an editor in front: these start from a shell
    for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
        if (!rt.model().at(i).file && !rt.model().at(i).page()) { rt.send(App::Msg{App::SelectTab{TabIndex{i}}}); break; }
    for (const Keymap km : {Keymap::mac, Keymap::pc}) {
        g_km = km;
        std::printf("    (the %s's keys)\n", km == Keymap::mac ? "Mac" : "PC");
        editor_in(rt, ok);
    }
    g_km = native_keymap();
    // ── from the terminal to the editor: ⌘-click a file the output names ──
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir = fs::temp_directory_path(ec) / ("hand-ref-" + std::to_string(rt.model().env.entropy & 0xffff));
        fs::create_directories(dir / "src", ec);
        { std::ofstream f(dir / "src" / "main.cpp"); for (int i = 1; i <= 30; ++i) f << "line " << i << "\n"; }
        const std::string D = dir.generic_string();
        const std::size_t tabs0 = rt.model().tab_count();
        // the shell is in D and a compiler said where it broke
        rt.send(App::Msg{App::Output{"\x1b]7;file://localhost" + std::string(D.starts_with('/') ? "" : "/") + D + "\a\x1b[2J\x1b[Hsrc/main.cpp:12:5: error: expected ';'\r\n", rt.model().tab().sid}});
        for (int i = 0; i < 3; ++i) rt.tick();
        const auto ref = rt.model().tab().term->path_at(3, 0);
        ok(ref && ref->path == "src/main.cpp" && ref->line == 12 && ref->col == 5 && ref->c0 == 0 && ref->c1 == 17,
           "a compiler's file:line:col in the output is a file reference, its cells and position");
        ok(!rt.model().tab().term->path_at(25, 0), "...the message after it is not");
        const auto& mt = rt.model().metrics;
        const float top = hand::detail::term_top(rt.model()), left = hand::detail::term_left(rt.model());
        const Vec2 at{left + mt.origin_x + mt.cell_w * 4.5f, top + mt.origin_y + mt.cell_h * 0.5f};
        const Mods cmd = Mods::cmd(false, native_keymap());
        rt.window().push(MouseMove{at, Vec2{1.0f, 0.0f}, cmd});
        rt.tick();
        ok(rt.model().tab().hover_ref.row == 0 && rt.model().tab().hover_ref.c1 == 17, "⌘ over it: it reads as a link (underlined, pointer)");
        rt.window().push(MouseDown{at, MouseButton::left, cmd, 1});
        rt.window().push(MouseUp{at, MouseButton::left, cmd});
        rt.tick();
        rt.settle([&](const App::Model& m) { return m.tab().file.has_value(); }, std::chrono::milliseconds(2000));
        if (rt.model().tab().file && rt.model().tab().file->loading) {   // the demo reads nothing: the bytes a real read sends
            std::string text;
            for (int i = 1; i <= 30; ++i) text += "line " + std::to_string(i) + "\n";
            rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, rt.model().tab().file->path, std::move(text), "", false}});
        }
        for (int i = 0; i < 3; ++i) rt.tick();
        const auto* fd = rt.model().tab().file ? &*rt.model().tab().file : nullptr;
        ok(fd && fd->path == D + "/src/main.cpp" && rt.model().tab_count() == tabs0 + 1 && fd->st.ed.cursor().line == 11,
           "⌘-click opens it in an editor tab, at that line");
        {
            const SessionId shell_sid = rt.model().at(rt.model().active() - 1).sid, file_sid = rt.model().tab().sid;
            rt.press_key(Key::grave, Mods{.ctrl = true});
            ok(rt.model().tab().sid == shell_sid, "ctrl+` from the editor: back to the shell it came from");
            rt.press_key(Key::grave, Mods{.ctrl = true});
            ok(rt.model().tab().sid == file_sid && rt.model().tab().input.empty(), "...and again: back to the file (nothing typed into the shell)");
        }
        if (rt.model().tab().file) rt.send(App::Msg{App::CloseTab{TabIndex{rt.model().active()}, Confirm::given}});
        rt.send(App::Msg{App::Output{"nope/missing.txt:3\r\n", rt.model().tab().sid}});
        rt.tick();
        const auto serial = rt.model().toast.serial;
        rt.send(App::Msg{App::OpenRef{"nope/missing.txt", 3}});
        rt.settle([&](const App::Model& m) { return m.toast.serial != serial; }, std::chrono::milliseconds(2000));
        ok(rt.model().toast.serial != serial && !rt.model().tab().file && rt.model().tab_count() == tabs0, "a file that is not there: a note, not an empty tab");
        fs::remove_all(dir, ec);
    }
    // ── saving: trailing blanks off the lines you changed, one final newline ──
    {
        const std::size_t tabs0 = rt.model().tab_count();
        rt.send(App::Msg{App::OpenFile{"/tmp/hand-tidy.txt"}});
        rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, "/tmp/hand-tidy.txt", "keep me   \nedit", "", false}});
        for (int i = 0; i < 3; ++i) rt.tick();
        rt.send(App::Msg{App::EditorOp{TextEditorOp{[](TextEditorState& s) { s.ed.set_cursor({1, 4}, false); s.ed.insert_text(" this   "); s.ed.set_cursor({1, 0}, false); }}}});
        rt.press_key(Key::s, primary());
        for (int i = 0; i < 3; ++i) rt.tick();
        const auto* fd = rt.model().tab().file ? &*rt.model().tab().file : nullptr;
        ok(fd && fd->st.ed.text() == "keep me   \nedit this\n",
           ("saving trims the line you changed, adds the final newline, and leaves untouched lines as they were (" + (fd ? fd->st.ed.text() : std::string{}) + ")").c_str());
        if (rt.model().tab().file) rt.send(App::Msg{App::CloseTab{TabIndex{rt.model().active()}, Confirm::given}});
        for (int i = 0; i < 3; ++i) rt.tick();
        ok(rt.model().tab_count() == tabs0, "...and the tab closes clean");
    }
    // ── every editor.* setting does what it says ──
    {
        using E = mayag::Edit<App::Model>;
        const auto cfg = [&](auto f) { rt.send(App::Msg{E{[f](App::Model& mm) { const Config before = mm.cfg; f(mm.cfg); App::apply(mm, before); }}}); };
        const auto doc = [&]() -> const FileDoc* { const auto& t = rt.model().tab(); return t.file ? &*t.file : nullptr; };
        const std::size_t tabs0 = rt.model().tab_count();
        rt.send(App::Msg{App::OpenFile{"/tmp/hand-settings.py"}});
        rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, "/tmp/hand-settings.py", "def f():\n  return 1\n", "", false}});
        for (int i = 0; i < 3; ++i) rt.tick();
        ok(doc() && doc()->st.ed.tab_width == 2 && doc()->st.ed.soft_tabs, "tab_size / indent_with auto: a 2-space file stays 2-space");
        cfg([](Config& c) { c.editor_tab_size = 8; c.editor_indent = 2; });
        ok(doc() && doc()->st.ed.tab_width == 8 && !doc()->st.ed.soft_tabs, "...set: every open file takes 8-wide tabs at once");
        cfg([](Config& c) { c.editor_auto_pairs = false; c.editor_auto_indent = false; c.editor_completion = false; });
        rt.send(App::Msg{App::EditorOp{TextEditorOp{[](TextEditorState& s) {
            s.ed.set_cursor({1, 10}, false); s.ed.newline(); text_editor_ops::text(s, "(re"); }}}});
        ok(doc() && doc()->st.ed.line(2) == "(re" && !doc()->st.comp_open,
           ("auto_indent / auto_pairs / completion off: a bare new line, no closer, no popup (" + (doc() ? doc()->st.ed.line(2) : std::string{}) + ")").c_str());
        cfg([](Config& c) { c.editor_auto_pairs = true; c.editor_auto_indent = true; c.editor_completion = true; c.editor_tab_size = 0; c.editor_indent = 0; });
        rt.send(App::Msg{App::EditorOp{TextEditorOp{[](TextEditorState& s) { s.ed.set_cursor({0, 8}, false); s.ed.newline(); text_editor_ops::text(s, "("); }}}});
        ok(doc() && doc()->st.ed.line(1) == "  ()", ("...on again: Enter after ':' indents, '(' closes itself (" + (doc() ? doc()->st.ed.line(1) : std::string{}) + ")").c_str());
        // autosave after typing: written a second after the last edit
        cfg([](Config& c) { c.editor_autosave = 2; });
        rt.send(App::Msg{E{[](App::Model& mm) { if (mm.tab().file) mm.tab().file->edited_at = mm.time - 2.0; }}});
        const bool dirty_before = doc() && doc()->st.ed.dirty();
        rt.send(App::Msg{App::AutoSave{}});
        for (int i = 0; i < 3; ++i) rt.tick();
        if (doc() && doc()->st.ed.dirty())
            std::printf("    autosave: dirty before %d, saving %d, disk_changed %d, edited_at %s, time %.2f\n", dirty_before, doc()->saving.has_value(),
                        doc()->st.disk_changed, doc()->edited_at ? std::to_string(*doc()->edited_at).c_str() : "-", rt.model().time);
        ok(doc() && !doc()->st.ed.dirty(), "autosave after typing: the file is written once the typing stops");
        // autosave on leave: another tab to the front writes the file
        cfg([](Config& c) { c.editor_autosave = 1; });
        rt.send(App::Msg{App::EditorOp{TextEditorOp{[](TextEditorState& s) { text_editor_ops::text(s, "x"); }}}});
        const SessionId sid = rt.model().tab().sid;
        rt.send(App::Msg{App::SelectTab{TabIndex{0}}});
        rt.send(App::Msg{App::AutoSave{}});
        for (int i = 0; i < 3; ++i) rt.tick();
        const auto at = rt.model().tabs.find(sid);
        ok(at && rt.model().at(*at).file && !rt.model().at(*at).file->st.ed.dirty(), "autosave on leave: switching tabs writes the file you left");
        cfg([](Config& c) { c.editor_autosave = 0; });
        // the command palette: ⌘⇧P, type a name, ⏎ runs it
        if (at) rt.send(App::Msg{App::SelectTab{TabIndex{*at}}});
        rt.press_key(Key::p, Mods::cmd(true));
        const bool opened = doc() && doc()->st.cmd_open;
        rt.window().type("dupl");
        rt.tick();
        const int lines0 = doc() ? doc()->st.ed.line_count() : 0;
        rt.press_key(Key::enter);
        ok(opened && doc() && !doc()->st.cmd_open && doc()->st.ed.line_count() == lines0 + 1,
           "the command palette finds 'Duplicate lines' by a few letters and runs it");
        if (at) rt.send(App::Msg{App::CloseTab{TabIndex{*at}, Confirm::given}});
        for (int i = 0; i < 3; ++i) rt.tick();
        ok(rt.model().tab_count() == tabs0, "...and the tab closes clean");
    }
}

namespace {
void editor_in(Runtime& rt, Check& ok) {
    const std::size_t tabs0 = rt.model().tab_count();
    const std::size_t shell_tab = rt.model().active();
    const std::string path = "/tmp/hand-selftest/notes.cpp";

    // the pane's open action: a new tab beside the shell, in front
    rt.send(App::Msg{App::PaneOp{FilePaneOp{[path](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::open, path}); }}}});
    ok(rt.model().tab_count() == tabs0 + 1 && rt.model().tab().file && rt.model().tab().file->path == path,
       "opening a file from the pane makes an editor tab in front");
    ok(rt.model().active() == shell_tab + 1, "...right beside the tab it came from");
    ok(!rt.model().tab().pty && !rt.model().tab().launch, "an editor tab starts no shell");
    const SessionId sid = rt.model().tab().sid;
    rt.send(App::Msg{App::FileLoaded{sid, path, "int main() {\n    return 0;\n}\n", "", false}});
    for (int i = 0; i < 3; ++i) rt.tick();
    const auto& d = [&]() -> const FileDoc& { return *rt.model().tab().file; };
    ok(!d().loading && d().st.ed.line_count() == 4 && d().st.ed.language->name == "C++", "the text arrives, in C++");

    // the same file again: its tab, not a second one
    rt.send(App::Msg{App::OpenFile{path}});
    ok(rt.model().tab_count() == tabs0 + 1, "opening it again brings its tab, not another");

    // typing goes into the file
    rt.press_key(Key::down);
    rt.press_key(Key::end);
    rt.window().type(" // done");
    rt.tick();
    ok(d().st.ed.line(1) == "    return 0; // done", "typed text lands in the file at the caret");
    ok(d().st.ed.dirty(), "...and the file is unsaved");
    ok(rt.model().tab().input.empty(), "nothing is sent to any pty");

    // the editor's chords: find
    rt.press_key(Key::f, primary());
    ok(d().st.find_open, "the find key opens find in the file");
    rt.window().type("return");
    rt.tick();
    ok(d().st.matches.size() == 1, "...and finds what is typed");
    rt.press_key(Key::escape);
    ok(!d().st.find_open, "escape closes find");

    // completion through the real input: a prefix of a word the file uses
    rt.press_key(Key::end);
    rt.press_key(Key::enter);
    rt.window().type("ret");
    rt.tick();
    ok(d().st.comp_open && !d().st.comp.empty() && d().st.comp[0].word == "return", "typing offers the file's words, best first");
    rt.press_key(Key::tab);
    ok(!d().st.comp_open && d().st.ed.line(d().st.ed.cursor().line).find("return") != std::string::npos, "tab takes the completion");
    rt.press_key(Key::z, primary());   // undo it, and the newline
    rt.press_key(Key::z, primary());

    // someone else changed the file: edited here, so the editor asks
    rt.send(App::Msg{App::FileStat{sid, 777}});
    ok(d().st.disk_changed, "an outside change to an edited file is announced, the edits kept");

    // the window keeps its chords: ctrl+tab goes back to the shell and returns
    rt.press_key(Key::tab, with(Mods{.shift = true, .ctrl = true}));
    ok(!rt.model().tab().file, "ctrl+shift+tab still switches tabs from an editor");
    rt.press_key(Key::tab, with(Mods{.ctrl = true}));
    ok(rt.model().tab().file.has_value(), "...and back");

    // close with unsaved edits: asked, even though close.confirm may be never
    rt.press_key(Key::w, with(Mods{.shift = true, .ctrl = true}));
    ok(rt.model().dialog.ask && rt.model().dialog.ask->kind == Ask::Kind::close_file, "closing unsaved edits asks first");
    rt.press_key(Key::escape);
    ok(rt.model().tab_count() == tabs0 + 1 && d().st.ed.dirty(), "cancel keeps the tab and the edits");

    // save, then close: no question
    rt.press_key(Key::s, primary());
    for (int i = 0; i < 3; ++i) rt.tick();
    ok(!d().st.ed.dirty(), "the save key saves");
    rt.press_key(Key::w, with(Mods{.shift = true, .ctrl = true}));
    for (int i = 0; i < 3; ++i) rt.tick();
    if (rt.model().dialog.ask) rt.press_key(Key::escape);   // a close.confirm = always run
    for (int i = 0; i < 3; ++i) rt.tick();
    ok(rt.model().tab_count() == tabs0 || rt.model().dialog.ask.has_value(), "a saved file's tab closes");

    // "save" from the dialog: the tab closes once the write lands
    if (rt.model().tab_count() == tabs0) {
        rt.send(App::Msg{App::OpenFile{path}});
        rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, path, "x\n", "", false}});
        rt.window().type("y");
        rt.tick();
        rt.press_key(Key::w, with(Mods{.shift = true, .ctrl = true}));
        rt.press_key(Key::enter);   // the focused action: save
        for (int i = 0; i < 4; ++i) rt.tick();
        ok(rt.model().tab_count() == tabs0, "\"save\" in the dialog saves, then closes the tab");
    }

    {   // a remote file read once reopens AT ONCE (its text as it was), and one
        // stat confirms it -- a round trip, not a whole read before you see it
        Host box;
        box.alias = "box";
        box.hostname = "box.example";
        const std::string rp = "/srv/app/main.py";
        const auto close_front = [&] {
            rt.send(App::Msg{App::CloseTab{TabIndex{rt.model().active()}, Confirm::given}});
            for (int i = 0; i < 3; ++i) rt.tick();
        };
        rt.send(App::Msg{App::OpenFile{.path = rp, .host = box}});
        ok(rt.model().tab().file && rt.model().tab().file->loading, "a remote file opens loading (nothing read yet)");
        rt.send(App::Msg{App::FileLoaded{.sid = rt.model().tab().sid, .path = rp, .text = "print('hi')\n", .mtime = 42}});
        close_front();
        rt.send(App::Msg{App::OpenFile{.path = rp, .host = box}});
        const FileDoc* doc = rt.model().tab().file ? &*rt.model().tab().file : nullptr;
        ok(doc && !doc->loading && doc->st.ed.text() == "print('hi')\n" && doc->disk_mtime == 42,
           "reopened, it shows at once with its change token (no read to wait for)");
        rt.window().type("x");
        rt.tick();
        close_front();
        rt.send(App::Msg{App::OpenFile{.path = rp, .host = box}});
        ok(rt.model().tab().file && rt.model().tab().file->loading, "edited and discarded: forgotten, read afresh (never a version the host lacks)");
        close_front();
    }
    {   // one write per file at a time: a second save while one is in flight
        // waits, then writes the newest text (two at once raced on one temp file)
        rt.send(App::Msg{App::OpenFile{"/tmp/hand-selftest/queue.txt"}});
        const SessionId qs = rt.model().tab().sid;
        rt.send(App::Msg{App::FileLoaded{qs, "/tmp/hand-selftest/queue.txt", "a\n", "", false}});
        rt.send(App::Msg{mayag::Edit<App::Model>{[](App::Model& mm) { mm.cfg.demo = false; }}});   // real saves, answered by hand below
        rt.send(App::Msg{mayag::Edit<App::Model>{[](App::Model& mm) {
            auto& fd = *mm.tab().file;
            fd.saving = 7;   // a write is in flight
            text_editor_ops::text(fd.st, "b");
        }}});
        rt.press_key(Key::s, primary());
        ok(rt.model().tab().file->save_again && rt.model().tab().file->saving == 7u, "saving while a write is in flight waits for it");
        rt.send(App::Msg{mayag::Edit<App::Model>{[](App::Model& mm) { mm.cfg.demo = true; }}});   // the queued write lands without touching disk
        rt.send(App::Msg{App::FileSaved{qs, 7, {}, 5}});
        ok(!rt.model().tab().file->save_again && !rt.model().tab().file->saving && !rt.model().tab().file->st.ed.dirty(),
           "...then, once it lands, the newest text is written");
        rt.send(App::Msg{App::CloseTab{TabIndex{rt.model().active()}, Confirm::given}});
    }
    {   // the file pane on a remote host: a folder visited before shows at once on return
        using A = FilePaneAction;
        const bool was_open = rt.model().pane.open;
        rt.send(App::Msg{mayag::Edit<App::Model>{[](App::Model& mm) {
            Host box;
            box.alias = "box";
            box.hostname = "box.example";
            mm.pane.open = true;
            mm.pane.where = "box";
            mm.pane.host = box;
        }}});
        const auto go = [&](const std::string& p) {
            rt.send(App::Msg{App::PaneOp{FilePaneOp{[p](FilePaneState& s) { s.out.push_back({A::Kind::list, p}); }}}});
        };
        const auto listed = [&](const std::string& p, std::vector<FileEntry> es, App::Notice n = App::Notice::loud) {
            rt.send(App::Msg{App::PaneListed{rt.model().pane.token, p, std::move(es), "", n}});
        };
        const std::string top = "/srv/" + std::to_string(rt.model().pane.token);   // fresh per run of this suite
        go(top);
        ok(rt.model().pane.loading, "a remote folder never seen: listed (loading)");
        listed(top, {{.name = "app", .dir = true}, {.name = "notes.txt"}});
        go(top + "/app");
        listed(top + "/app", {{.name = "main.py"}});
        go(top);
        ok(!rt.model().pane.loading && rt.model().pane.entries.size() == 2 && rt.model().pane.path == top,
           "...seen before: shown at once, the re-list quiet behind it");
        listed(top, {{.name = "app", .dir = true}, {.name = "notes.txt"}, {.name = "new.log"}}, App::Notice::quiet);
        ok(rt.model().pane.entries.size() == 3 && rt.model().pane.fresh_at.count("new.log") == 1,
           "...and what changed since arrives a round trip later, glowing");
        rt.send(App::Msg{mayag::Edit<App::Model>{[was_open](App::Model& mm) {
            mm.pane.where.clear(); mm.pane.host.reset(); mm.pane.open = was_open; mm.pane.entries.clear(); mm.pane.path.clear();
        }}});
    }

    // ⌘P: the project's files, fuzzy-found. On the Mac from any tab; on the
    // PC ctrl+P in a shell is the shell's (history), so from an editor tab.
    const bool mac = g_km == Keymap::mac;
    if (!mac) {
        rt.press_key(Key::p, primary());
        ok(!rt.model().quick.open, "on the PC, ctrl+P in a shell stays the shell's");
        rt.send(App::Msg{App::OpenFile{"/tmp/hand-selftest/other.cpp"}});
        rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, "/tmp/hand-selftest/other.cpp", "x\n", "", false}});
    }
    rt.press_key(Key::p, primary());
    ok(rt.model().quick.open, "the quick-open key opens the file finder");
    rt.send(App::Msg{App::QuickListed{"/tmp/hand-selftest", {"src/app/editor.cpp", "src/app/pane.cpp", "README.md"}, false}});
    rt.window().type("pane");
    rt.tick();
    ok(!quick_open_ranked(rt.model()).empty() &&
           (*rt.model().quick.files)[static_cast<std::size_t>(quick_open_ranked(rt.model())[0].first)] == "src/app/pane.cpp",
       "...and finds the file by name");
    {   // a big project: every match is ranked (the best can be the 6000th),
        // and narrowing from the last query, or backing up to it, answers as
        // ranking from scratch does
        std::vector<std::string> many;
        for (int i = 0; i < 6000; ++i) many.push_back("lib/part" + std::to_string(i) + "/data_" + std::to_string(i) + ".txt");
        many.push_back("src/target.cpp");
        rt.send(App::Msg{App::QuickListed{"/tmp/hand-selftest", many, false}});
        for (int i = 0; i < 4; ++i) rt.press_key(Key::backspace);
        const auto rows = [&] {
            std::vector<int> r;
            for (const auto& [i, fm] : quick_open_ranked(rt.model())) r.push_back(i);
            return r;
        };
        rt.window().type("ta");
        rt.tick();
        const auto ta = rows();
        rt.window().type("rget");
        rt.tick();
        const auto narrowed = rows();
        ok(!narrowed.empty() && narrowed[0] == 6000, "quick open: the best file is found past the first thousands of matches");
        rt.model().quick.ranked.reset();
        ok(rows() == narrowed, "...typing on narrows the earlier matches to what ranking afresh finds");
        for (int i = 0; i < 4; ++i) rt.press_key(Key::backspace);
        rt.tick();
        const auto back = rows();
        rt.model().quick.ranked.reset();
        ok(back == ta && rows() == ta, "...and backspace gives the shorter query's answer back");
    }
    rt.press_key(Key::escape);
    ok(!rt.model().quick.open, "escape closes it");

    // ⌘⇧F: text across the project, landing on the line
    rt.press_key(Key::f, primary(true));
    ok(rt.model().search_all.open, "the search-text key opens the search");
    rt.window().type("needle");
    rt.tick();
    const std::uint64_t tok = rt.model().search_all.token;
    rt.send(App::Msg{App::SearchAllDone{tok - 1, "/tmp/hand-selftest", {{"stale.cpp", 0, 0, 6, "needle"}}, false, ""}});
    ok(std::none_of(rt.model().search_all.hits.begin(), rt.model().search_all.hits.end(),
                    [](const auto& h) { return h.file == "stale.cpp"; }),
       "an older query's answer is dropped");
    rt.send(App::Msg{App::SearchAllDone{tok, "/tmp/hand-selftest", {{"notes.cpp", 2, 4, 6, "    needle();"}}, false, ""}});
    ok(rt.model().search_all.hits.size() == 1, "the current query's answer is shown");
    rt.press_key(Key::enter);
    ok(!rt.model().search_all.open && rt.model().tab().file && rt.model().tab().file->path == "/tmp/hand-selftest/notes.cpp",
       "enter opens the hit's file");
    rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, "/tmp/hand-selftest/notes.cpp", "a\nb\n    needle();\n", "", false}});
    {
        const auto& ed = rt.model().tab().file->st.ed;
        ok(ed.primary_sel().start() == mayag::editor::Pos{2, 4} && ed.primary_sel().end() == mayag::editor::Pos{2, 10},
           "...with the match selected on its line");
    }
    rt.send(App::Msg{App::CloseTab{TabIndex{rt.model().active()}, Confirm::given}});
    if (!mac && rt.model().tab_count() > tabs0)   // other.cpp, opened for the PC's keys
        for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
            if (rt.model().at(i).file) { rt.send(App::Msg{App::CloseTab{TabIndex{i}, Confirm::given}}); break; }

    // a binary is not a tab: it goes to its app and the waiting tab closes
    rt.send(App::Msg{App::OpenFile{"/tmp/hand-selftest/logo.png"}});
    rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, "/tmp/hand-selftest/logo.png", "", "", true}});
    for (int i = 0; i < 3; ++i) rt.tick();
    ok(rt.model().tab_count() == tabs0 && !rt.model().tab().file, "a binary goes to its own app, no tab left behind");
    if (rt.model().active() != shell_tab) rt.send(App::Msg{App::SelectTab{TabIndex{shell_tab}}});
}
}  // namespace

}  // namespace hand::cli::checks

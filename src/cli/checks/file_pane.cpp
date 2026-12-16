// hand::cli::checks — the file pane as a file manager, on a real folder.
//
// Everything a person does in it, end to end through hand's own keys and
// tasks on a scratch folder under the temp dir: going up lands on the folder
// you left, a refresh keeps your place, each folder remembers where you
// were, back / forward; the sort turned around; the tree opens in place;
// marks (space, shift+arrows, ⌘A); new file / folder / a/b/c.txt typed in
// place, rename with its stem selected, a name already taken refused; copy,
// cut, paste, duplicate, drop onto a folder; the Trash and undo of every
// one; the menu by key; no match -> the project search.

#include "suites.hpp"
#include "../../app/detail.hpp"   // pane_props

#include <hand/app.hpp>
#include <hand/core/platform.hpp>

#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>

namespace hand::cli::checks {

using namespace mayag;
using namespace mayag::dsl;
namespace fs = std::filesystem;

void file_pane([[maybe_unused]] Runtime& rt, [[maybe_unused]] Vec2 size, Check& ok) {
    using E = mayag::Edit<App::Model>;
    using K = mayag::Key;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec) / ("hand-pane-" + std::to_string(self_pid()));
    fs::remove_all(root, ec);
    fs::create_directories(root / "alpha" / "inner", ec);
    fs::create_directories(root / "beta", ec);
    for (const char* f : {"a.txt", "b.md", "c.cpp"}) std::ofstream(root / f) << f;
    std::ofstream(root / "alpha" / "one.txt") << "1";
    std::ofstream(root / "alpha" / "two.txt") << "22";
    const std::string R = root.generic_string();

    // the pane on that folder, with real file operations (demo is off just here)
    rt.send(App::Msg{E{[](App::Model& m) { m.cfg.demo = false; m.cfg.files_watch = false; m.cfg.files_dirs_first = true;
                                           m.pane.ui.sort = FileSort::name; m.pane.ui.reverse = false; m.pane.undo.reset(); }}});
    if (!rt.model().pane.open) rt.send(App::Msg{App::TogglePane{}});
    const auto listed = [&](const std::string& dir) {
        return rt.settle([dir](const App::Model& m) { return m.pane.path == dir && !m.pane.loading; }, std::chrono::milliseconds(3000));
    };
    const auto settled = [&] {   // a change landed and the folder was read again
        rt.settle([](const App::Model& m) { return m.pane.busy.empty(); }, std::chrono::milliseconds(3000));
        for (int i = 0; i < 20; ++i) {
            rt.settle([](const App::Model&) { return false; }, std::chrono::milliseconds(15));
            rt.tick();
        }
    };
    const auto go = [&](const std::string& p) {
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[p](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::list, p}); }}}});
        listed(p);
        rt.tick();
    };
    const auto key = [&](K k, Mods md = {}) {
        rt.send(App::Msg{E{[](App::Model& m) { m.pane.ui.focused = true; }}});
        rt.press_key(k, md);
        rt.tick();
    };
    const auto type = [&](std::string_view s) { rt.type(std::string{s}); rt.tick(); };
    // the rows point into the props: hold them (a fresh copy per call, kept for a few)
    std::deque<FilePaneProps> held;
    const auto props_of = [&]() -> const FilePaneProps& {
        held.push_back(hand::detail::pane_props(rt.model()));
        if (held.size() > 4) held.pop_front();
        return held.back();
    };
    const auto sel_name = [&]() -> std::string {
        const auto rows = file_pane_rows(props_of(), rt.model().pane.ui);
        const int s = rt.model().pane.ui.sel;
        if (s < 0 || s >= static_cast<int>(rows.size()) || !rows[static_cast<std::size_t>(s)].e) return {};
        return rows[static_cast<std::size_t>(s)].e->name;
    };
    const auto select = [&](const std::string& name) {
        const auto rows = file_pane_rows(props_of(), rt.model().pane.ui);
        for (std::size_t q = 0; q < rows.size(); ++q)
            if (rows[q].e && rows[q].e->name == name)
                rt.send(App::Msg{E{[q](App::Model& m) { m.pane.ui.sel = static_cast<int>(q); m.pane.ui.marked.clear(); }}});
        rt.tick();
    };
    const Mods cmd = Mods::cmd();
    const auto exists = [&](const fs::path& p) { std::error_code e2; return fs::exists(p, e2); };

    go(R);
    ok(rt.model().pane.path == R && rt.model().pane.entries.size() == 5, "the pane lists a real folder (2 folders, 3 files)");

    // ── where you have been (files.view list: Enter goes into a folder) ──
    rt.send(App::Msg{E{[](App::Model& m) { m.cfg.files_tree = false; }}});
    select("alpha");
    key(K::enter);
    listed(R + "/alpha");
    select("two.txt");
    key(K::backspace);
    listed(R);
    rt.tick();
    ok(sel_name() == "alpha", "going up lands on the folder you came out of");
    key(K::enter);
    listed(R + "/alpha");
    rt.tick();
    ok(sel_name() == "two.txt", "...and going back in, on the file you left selected");
    select("one.txt");
    key(K::f5);
    rt.settle([](const App::Model& m) { return !m.pane.loading; }, std::chrono::milliseconds(2000));
    rt.tick();
    ok(sel_name() == "one.txt", "a refresh keeps the selection");
    key(K::left, Mods{.alt = true});
    listed(R);
    ok(rt.model().pane.path == R && !rt.model().pane.forward.empty(), "\u2325\u2190 goes back");
    key(K::right, Mods{.alt = true});
    listed(R + "/alpha");
    ok(rt.model().pane.path == R + "/alpha", "...and \u2325\u2192 forward again");
    key(K::bracket_left);
    listed(R);
    rt.send(App::Msg{E{[](App::Model& m) { m.cfg.files_tree = true; }}});   // the tree from here on

    // ── the order ──
    {
        const auto first_file = [&] {
            const auto rows = file_pane_rows(props_of(), rt.model().pane.ui);
            for (const auto& r : rows) if (r.e && !r.e->dir) return r.e->name;
            return std::string{};
        };
        const std::string before = first_file();
        key(K::s, Mods{.shift = true});
        const std::string after = first_file();
        ok(before == "a.txt" && after == "c.cpp" && rt.model().pane.ui.reverse, "S turns the sort around (folders stay on top)");
        key(K::s, Mods{.shift = true});
    }

    // ── the tree ──
    select("alpha");
    key(K::right);
    rt.settle([&](const App::Model& m) { return m.pane.children->count(R + "/alpha") > 0; }, std::chrono::milliseconds(2000));
    rt.tick();
    {
        const auto rows = file_pane_rows(props_of(), rt.model().pane.ui);
        bool nested = false;
        for (const auto& r : rows) nested = nested || (r.e && r.e->name == "one.txt" && r.depth == 1);
        ok(rt.model().pane.path == R && nested, "\u2192 on a folder opens it in place (its files indented under it)");
        key(K::right);
        ok(sel_name() == "inner", "...\u2192 again steps into it");
        key(K::left);
        ok(sel_name() == "alpha", "...\u2190 back up to it");
        key(K::left);
        ok(!rt.model().pane.ui.expanded.count(R + "/alpha"), "...and \u2190 closes it");
    }

    // ── new: a file, a folder, a path, a name already taken ──
    select("a.txt");
    key(K::a);
    ok(rt.model().pane.ui.naming.has_value(), "a starts a new name in place");
    type("new.txt");
    key(K::enter);
    settled();
    ok(exists(root / "new.txt") && sel_name() == "new.txt", "...Enter makes the file, and it is selected");
    key(K::a, Mods{.shift = true});
    type("made");
    key(K::enter);
    settled();
    ok(fs::is_directory(root / "made", ec), "A makes a folder");
    ok(sel_name() == "made", "...and lands on it");
    key(K::a);
    type("inside.txt");
    key(K::enter);
    settled();
    ok(exists(root / "made" / "inside.txt") && rt.model().pane.ui.expanded.count(R + "/made"),
       "a on a folder makes the file inside it, and opens it to show it");
    select("a.txt");
    key(K::a);
    type("deep/er/x.txt");
    key(K::enter);
    settled();
    ok(exists(root / "deep" / "er" / "x.txt"), "a name with slashes makes the folders on its way");
    select("a.txt");
    key(K::a);
    type("b.md");
    key(K::enter);
    ok(rt.model().pane.ui.naming && !rt.model().pane.ui.naming->error.empty(), "a name already here is refused, and says why");
    key(K::escape);
    ok(!rt.model().pane.ui.naming, "esc lets it go");

    // ── rename ──
    select("c.cpp");
    key(K::r);
    {
        const auto& n = rt.model().pane.ui.naming;
        ok(n && n->text.anchor == 0 && n->text.caret == 1, "r renames: the name without its extension is selected");
    }
    type("renamed");
    key(K::enter);
    settled();
    ok(exists(root / "renamed.cpp") && !exists(root / "c.cpp") && sel_name() == "renamed.cpp", "...typing replaces it, the extension stays");
    key(K::z, cmd);
    settled();
    ok(exists(root / "c.cpp") && !exists(root / "renamed.cpp"), "\u2318Z takes the rename back");

    // ── marks ──
    select("a.txt");
    key(K::space);
    key(K::space);
    ok(rt.model().pane.ui.marked.size() == 2, "space marks, then moves on");
    key(K::escape);
    ok(rt.model().pane.ui.marked.empty(), "esc unmarks");
    select("a.txt");
    key(K::down, Mods{.shift = true});
    key(K::down, Mods{.shift = true});
    ok(rt.model().pane.ui.marked.size() == 3, "shift+\u2193 marks a run");
    key(K::a, cmd);
    {
        std::size_t shown = 0;
        for (const auto& r : file_pane_rows(props_of(), rt.model().pane.ui)) shown += r.e ? 1 : 0;
        ok(rt.model().pane.ui.marked.size() == shown && shown > 5, "\u2318A marks everything shown (the open folders' rows too)");
    }
    key(K::escape);

    // ── duplicate, copy / paste, cut / paste, a drop ──
    select("a.txt");
    key(K::d, cmd);
    settled();
    ok(exists(root / "a copy.txt"), "\u2318D duplicates beside it, as \u201Ca copy.txt\u201D");
    key(K::d, cmd);
    settled();
    ok(exists(root / "a copy 2.txt") || exists(root / "a copy copy.txt"), "...and again, never over the first copy");
    select("b.md");
    key(K::y);
    ok(rt.model().pane.clip.size() == 1 && !rt.model().pane.clip_cut, "y copies it to the pane's clipboard");
    select("beta");
    key(K::right);
    rt.settle([&](const App::Model& m) { return m.pane.children->count(R + "/beta") > 0; }, std::chrono::milliseconds(2000));
    select("beta");
    key(K::p);
    settled();
    ok(exists(root / "beta" / "b.md") && exists(root / "b.md"), "p pastes it into the open folder (the original stays)");
    select("a.txt");
    key(K::x);
    select("made");
    key(K::p);
    settled();
    ok(exists(root / "made" / "a.txt") && !exists(root / "a.txt"), "x then p moves it");
    key(K::z, cmd);
    settled();
    ok(exists(root / "a.txt") && !exists(root / "made" / "a.txt"), "\u2318Z moves it back");
    // a drag onto a folder: the widget's drop, as the release makes it
    {
        const std::string src = (root / "c.cpp").generic_string();
        const auto rows = file_pane_rows(props_of(), rt.model().pane.ui);
        int to = -1;
        for (std::size_t q = 0; q < rows.size(); ++q) if (rows[q].e && rows[q].e->name == "made" && rows[q].depth == 0) to = static_cast<int>(q);
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[src, to](FilePaneState& s) {
            FileDrag d; d.on = true; d.paths = {src}; d.over = to; d.release = true;
            s.drag = d;
        }}}});
        settled();
        ok(exists(root / "made" / "c.cpp") && !exists(root / "c.cpp"), "dropping a file on a folder moves it there");
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[src, to](FilePaneState& s) {
            FileDrag d; d.on = true; d.paths = {src}; d.over = to; d.release = true;
            s.drag = d;
        }}}});
        settled();
        ok(!exists(root / "made" / "made"), "...a folder never into itself");
    }
    // files dropped from the OS file manager (a DropEvent, through the window)
    {
        const fs::path outside = root.parent_path() / ("hand-drop-" + std::to_string(self_pid()) + " x.txt");
        std::ofstream(outside) << "dropped";
        const auto& mm = rt.model();
        const float px = mm.cfg.files_left ? mm.pane.width * 0.5f : mm.win.x - mm.pane.width * 0.5f;
        rt.window().push(DropEvent{{outside.generic_string()}, Vec2{px, mm.win.y * 0.5f}});
        rt.tick();
        settled();
        ok(exists(root / outside.filename()) && exists(outside), "files dropped from the OS on the pane are copied into its folder");
        const float tx = mm.cfg.files_left ? mm.pane.width + 40.0f : 40.0f;
        const auto msg = App::on(rt.model(), DropEvent{{outside.generic_string()}, Vec2{tx, mm.win.y * 0.5f}});
        const auto* pm = msg ? std::get_if<hand::msg::PaneMsg>(static_cast<const hand::msg::AnyBase*>(&*msg)) : nullptr;
        const auto* dr = pm ? std::get_if<App::Dropped>(pm) : nullptr;
        ok(dr && !dr->on_pane && dr->paths.size() == 1, "...dropped on the terminal, they are for the shell, not the pane");
        fs::remove(outside, ec);
    }

    // ── the Trash: no single key deletes, and it always asks ──
    select("b.md");
    key(K::d);
    key(K::del);
    settled();
    ok(exists(root / "b.md") && !rt.model().dialog.ask, "d and Delete alone never delete (no one-key deletes)");
    key(K::backspace, cmd);
    const bool asked = rt.model().dialog.ask.has_value();
    rt.press_key(K::enter);   // Enter is cancel: a stray one keeps the file
    settled();
    ok(asked && exists(root / "b.md") && !rt.model().dialog.ask, "\u2318\u232B asks first, and a stray Enter cancels");
    key(K::backspace, cmd);
    rt.send(App::Msg{App::Answer::choose(1)});   // the "move to Trash" button
    settled();
    ok(!exists(root / "b.md") && rt.model().pane.undo.has_value(), "...only the Trash button moves it to the Trash");
    ok(rt.model().toast.card && rt.model().toast.card->action == "undo", "...and the toast offers undo");
    key(K::z, cmd);
    settled();
    ok(exists(root / "b.md"), "\u2318Z brings it back from the Trash");

    // ── the menu by key ──
    select("a.txt");
    key(K::m);
    ok(rt.model().pane.ui.menu.has_value() && rt.model().pane.ui.menu->row >= 0, "m opens the row's menu");
    {
        const auto items = file_pane_menu(props_of(), rt.model().pane.ui,
                                          file_pane_rows(props_of(), rt.model().pane.ui), rt.model().pane.ui.menu->row);
        bool rename = false, trash = false, dup = false;
        for (const auto& it : items) {
            rename = rename || it.item.label.rfind("Rename", 0) == 0;
            trash = trash || it.item.label.find("Trash") != std::string::npos;
            dup = dup || it.item.label.rfind("Duplicate", 0) == 0;
        }
        ok(rename && trash && dup, "...with rename, duplicate and the Trash in it, keys shown");
    }
    key(K::down);
    key(K::enter);   // its first item: Open
    rt.tick();
    ok(!rt.model().pane.ui.menu, "\u2193 \u23CE runs an item, and the menu goes");
    if (rt.model().tab().file) rt.send(App::Msg{App::CloseTab{TabIndex{rt.model().active()}, Confirm::given}});
    for (int i = 0; i < 4; ++i) rt.tick();

    // ── a filter with no match: the project is one key away ──
    rt.send(App::Msg{E{[](App::Model& m) { m.pane.ui.focused = true; }}});
    key(K::slash);
    type("zzqq");
    key(K::enter);
    ok(rt.model().quick.open && rt.model().quick.q.text == "zzqq", "no match here: Enter searches below here for it (\u2318P, typed in)");
    rt.send(App::Msg{App::QuickOpen{}});   // closed again

    // ── put things back for the suites after ──
    rt.send(App::Msg{E{[](App::Model& m) { m.pane.ui.expanded.clear(); m.pane.clip.clear(); m.pane.undo.reset(); }}});

    // ── the layout: the panel is the window's, the tabs the content's ──
    {
        rt.send(App::Msg{App::NewTab{}});   // two tabs: the strip is there
        for (int i = 0; i < 60; ++i) rt.tick();
        const auto pane = rt.node_rect("files");
        const auto strip = rt.node_rect("tabs");
        const auto band = rt.node_rect("files.titlebar");
        const float W = rt.model().win.x, H = rt.model().win.y;
        ok(pane && pane->top() < 1.0f && std::fabs(pane->height() - H) < 1.0f,
           "the file pane runs the window's full height (not under the tab strip)");
        ok(strip && pane && (rt.model().cfg.files_left ? strip->left() >= pane->right() - 1.0f : strip->right() <= pane->left() + 1.0f) &&
               std::fabs(strip->width() - (W - pane->width())) < 2.0f,
           "the tab strip spans the content beside it, and nothing else");
        ok(band && strip && std::fabs(band->top() - strip->top()) < 1.0f && std::fabs(band->height() - strip->height()) < 1.0f,
           "the pane's title band sits level with the strip: one line of chrome");
        // a press on the strip's band over the pane's x is the pane's, not a tab's
        ok(!hand::detail::in_strip(rt.model(), Vec2{pane->center().x, strip->center().y}) &&
               hand::detail::in_strip(rt.model(), strip->center()),
           "the strip's hit area is its own column");
        // docked right, with no system title bar: the window's buttons go with the corner
        rt.send(App::Msg{E{[](App::Model& m) { m.cfg.files_left = false; m.cfg.decorations = false; App::fit(m); }}});
        for (int i = 0; i < 6; ++i) rt.tick();
        const auto pclose = rt.node_rect(dsl::part_id("files", dsl::tab_part_window + 2));
        ok(pclose && std::fabs(pclose->right() - W) < 1.0f && std::fabs(pclose->top()) < 1.0f &&
               !rt.node_rect(dsl::part_id("tabs", dsl::tab_part_window + 2)).has_value(),
           "docked right: the window's \u2212 \u25A1 \u00D7 sit in the pane's band, flush in the corner");
        rt.send(App::Msg{E{[](App::Model& m) { m.cfg.files_left = true; App::fit(m); }}});
        for (int i = 0; i < 6; ++i) rt.tick();
        ok(rt.node_rect(dsl::part_id("tabs", dsl::tab_part_window + 2)).has_value() &&
               !rt.node_rect(dsl::part_id("files", dsl::tab_part_window + 2)).has_value(),
           "docked left: they are the strip's again");
    }
    // ── each tab's pane ──
    {
        const std::size_t second = rt.model().active();
        rt.send(App::Msg{App::SelectTab{TabIndex{0}}});
        for (int i = 0; i < 4; ++i) rt.tick();
        go(R + "/alpha");
        select("two.txt");
        const std::string first_path = rt.model().pane.path;
        rt.send(App::Msg{App::SelectTab{TabIndex{second}}});
        for (int i = 0; i < 4; ++i) rt.tick();
        go(R);
        select("beta");
        rt.send(App::Msg{App::SelectTab{TabIndex{0}}});
        for (int i = 0; i < 4; ++i) rt.tick();
        ok(rt.model().pane.path == first_path && sel_name() == "two.txt",
           "back on a tab, the pane shows what it showed there (folder and selection), at once");
        rt.send(App::Msg{App::SelectTab{TabIndex{second}}});
        for (int i = 0; i < 4; ++i) rt.tick();
        ok(rt.model().pane.path == R && sel_name() == "beta", "...and the other tab its own");
        const float pw = rt.model().pane.width;
        rt.send(App::Msg{App::SelectTab{TabIndex{0}}});
        for (int i = 0; i < 4; ++i) rt.tick();
        ok(rt.model().pane.open && rt.model().pane.width == pw, "the panel itself stays put across tabs");
        rt.send(App::Msg{App::CloseTab{TabIndex{second}, Confirm::given}});
        for (int i = 0; i < 60; ++i) rt.tick();
    }

    // ── the panel is the terminal's workspace, as a tree ───────────────────────────
    // A cd inside it reveals the shell's folder in place (never re-roots); a cd
    // above the top grows it upward; somewhere unrelated is a new workspace.
    // An editor tab is that shell's work: in front of it the tree doesn't move.
    {
        const fs::path proj = root.parent_path() / ("hand-proj-" + std::to_string(self_pid()));   // outside the tree so far
        fs::remove_all(proj, ec);
        fs::create_directories(proj / ".git", ec);
        fs::create_directories(proj / "src" / "deep", ec);
        std::ofstream(proj / "src" / "deep" / "x.cpp") << "x";
        const std::string P = proj.generic_string();
        const auto shell_in = [&](const std::string& d) {   // the shell cds there: its OSC 7, as a real one says it (file://host/C:/x on Windows)
            rt.send(App::Msg{App::Output{"\x1b]7;file://localhost" + std::string(d.starts_with('/') ? "" : "/") + d + "\a", rt.model().tab().sid}});
        };
        const auto landed = [&] {
            rt.settle([](const App::Model& m) { return !m.pane.loading; }, std::chrono::milliseconds(3000));
            for (int i = 0; i < 6; ++i) { rt.settle([](const App::Model&) { return false; }, std::chrono::milliseconds(10)); rt.tick(); }
        };
        const auto selected = [&] {
            const auto pp = hand::detail::pane_props(rt.model());
            const auto rows = file_pane_rows(pp, rt.model().pane.ui);
            const int s = rt.model().pane.ui.sel;
            return s >= 0 && s < static_cast<int>(rows.size()) && rows[static_cast<std::size_t>(s)].e ? file_row_path(rows[static_cast<std::size_t>(s)], pp.sep) : std::string{};
        };
        shell_in(P);
        landed();
        ok(rt.model().pane.path == P, "a cd somewhere unrelated: a new workspace, rooted there");
        shell_in(P + "/src/deep");
        landed();
        ok(rt.model().pane.path == P && rt.model().pane.ui.expanded.count(P + "/src") && rt.model().pane.ui.expanded.count(P + "/src/deep")
               && selected() == P + "/src/deep" && hand::detail::pane_props(rt.model()).shell_dir == P + "/src/deep",
           ("a cd inside the tree reveals the folder in place: opened down to it, selected, marked >_ -- the top stays (" + selected() + ")").c_str());
        shell_in(P + "/src");
        landed();
        ok(rt.model().pane.path == P && rt.model().pane.ui.expanded.count(P + "/src/deep") && selected() == P + "/src",
           "...cd .. moves the mark, and what was open stays open");
        const std::size_t shell_at = rt.model().active();
        const std::uint64_t tok = rt.model().pane.token;
        // a file the shell opened, in another folder: the panel stays the shell's
        rt.send(App::Msg{App::OpenFile{R + "/alpha/one.txt"}});
        rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, R + "/alpha/one.txt", "1\n", "", false}});
        landed();
        ok(rt.model().tab().file && rt.model().pane.path == P && rt.model().pane.token == tok,
           "an editor tab in front: the panel stays on its terminal's tree (it never jumps to the file's)");
        rt.send(App::Msg{App::SelectTab{TabIndex{shell_at}}});
        landed();
        ok(rt.model().pane.path == P && rt.model().pane.token == tok, "...and back on the terminal nothing moved either");
        {   // rules 6 and 7: an editor tab belongs to its terminal; ⌘P from it looks where the shell is
            const SessionId shell_sid = rt.model().tab().sid;
            rt.send(App::Msg{App::SelectTab{TabIndex{shell_at + 1}}});
            rt.tick();
            rt.send(App::Msg{App::QuickOpen{}});
            rt.tick();
            ok(rt.model().tab().file && rt.model().tab().file->from == shell_sid && rt.model().quick.open && rt.model().quick.root == P + "/src",
               ("⌘P from an editor tab searches its terminal's folder, not the file's (" + rt.model().quick.root + ")").c_str());
            rt.send(App::Msg{App::QuickKey{Key::escape, {}}});
            rt.send(App::Msg{App::OpenFile{R + "/beta/../a.txt"}});   // a file opened from an editor tab: still the same shell's
            rt.tick();
            ok(rt.model().tab().file && rt.model().tab().file->from == shell_sid, "a file opened from an editor tab belongs to the same terminal");
            rt.send(App::Msg{App::CloseTab{TabIndex{rt.model().active()}, Confirm::given}});
            rt.send(App::Msg{App::SelectTab{TabIndex{shell_at}}});
            landed();
        }
        rt.send(App::Msg{App::OpenFile{P + "/src/deep/x.cpp"}});
        rt.send(App::Msg{App::FileLoaded{rt.model().tab().sid, P + "/src/deep/x.cpp", "x\n", "", false}});
        landed();
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[d = P + "/src/deep"](FilePaneState& s) { s.expanded.insert(d); }}}});
        landed();
        {
            const auto pp = hand::detail::pane_props(rt.model());
            ok(pp.active_file == P + "/src/deep/x.cpp" && std::count(pp.open_files.begin(), pp.open_files.end(), P + "/src/deep/x.cpp") == 1,
               "a file open in a tab is marked in its terminal's tree, the one in front with an edge");
        }
        for (int k = 0; k < 2; ++k)
            for (std::size_t i = 0; i < rt.model().tab_count(); ++i)
                if (rt.model().at(i).file) { rt.send(App::Msg{App::CloseTab{TabIndex{i}, Confirm::given}}); break; }
        for (int i = 0; i < 4; ++i) rt.tick();
        // a cd above the top: the tree grows upward, what was open stays open
        shell_in(P + "/src/deep");
        landed();
        shell_in(proj.parent_path().generic_string());
        landed();
        ok(rt.model().pane.path == proj.parent_path().generic_string() && rt.model().pane.ui.expanded.count(P)
               && rt.model().pane.ui.expanded.count(P + "/src/deep"),
           "cd above the top: the tree grows upward and everything that was open stays open");
        // f: wherever you browsed, back to the shell's folder in the tree
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[d = P + "/src"](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::list, d}); }}}});
        landed();
        shell_in(P + "/src/deep");
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::follow, {}}); }}}});
        landed();
        ok(selected() == P + "/src/deep", ("f shows where the shell is, in the tree (" + selected() + ")").c_str());
        {   // the tree follows too: moving through it yourself stops it; a cd then moves only the >_ mark
            const std::string inner = rt.model().pane.path + "/deep";   // a folder inside the tree's current top
            rt.send(App::Msg{App::PaneOp{FilePaneOp{[](FilePaneState& s) { s.focused = true; s.sel = s.sel == 0 ? 1 : 0; }}}});
            const bool stopped = !hand::detail::pane_props(rt.model()).following;
            const int sel = rt.model().pane.ui.sel;
            shell_in(inner);
            landed();
            const bool stayed = rt.model().pane.ui.sel == sel && hand::detail::pane_props(rt.model()).shell_dir == inner;
            rt.send(App::Msg{App::PaneOp{FilePaneOp{[](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::follow, {}}); }}}});
            landed();
            ok(stopped && stayed && hand::detail::pane_props(rt.model()).following && selected() == inner,
               ("the tree follows too: moving through it stops it (a cd moves only the >_ mark); the chip follows again (" + selected() + ")").c_str());
        }
        // tree: Enter on a folder opens and closes it in place; the top never moves
        shell_in(P);
        landed();
        rt.send(App::Msg{E{[](App::Model& m) { m.pane.ui.expanded.clear(); }}});
        landed();
        const auto enter_on = [&](const std::string& d) {
            rt.send(App::Msg{App::PaneOp{FilePaneOp{[](FilePaneState& s) { s.focused = true; }}}});
            const auto pp = hand::detail::pane_props(rt.model());
            const auto rows = file_pane_rows(pp, rt.model().pane.ui);
            for (std::size_t q = 0; q < rows.size(); ++q)
                if (rows[q].e && file_row_path(rows[q], pp.sep) == d)
                    rt.send(App::Msg{App::PaneOp{FilePaneOp{[q](FilePaneState& s) { s.sel = static_cast<int>(q); }}}});
            if (auto op = file_pane_key(rt.model().pane.ui, hand::detail::pane_props(rt.model()), Key::enter, Mods{})) rt.send(App::Msg{App::PaneOp{*op}});
            landed();
        };
        enter_on(P + "/src");
        const bool opened = rt.model().pane.path == P && rt.model().pane.ui.expanded.count(P + "/src");
        enter_on(P + "/src");
        ok(opened && rt.model().pane.path == P && !rt.model().pane.ui.expanded.count(P + "/src"),
           "files.view tree: Enter on a folder opens it in place, again closes it -- the top never moves");
        // list: one folder at a time, moving with the shell's cd
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::layout, "list"}); }}}});
        landed();
        shell_in(P + "/src/deep");
        landed();
        const bool moved = rt.model().pane.path == P + "/src/deep";
        shell_in(P + "/src");
        landed();
        enter_on(P + "/src/deep");
        ok(moved && rt.model().pane.path == P + "/src/deep", "files.view list: the panel moves with the shell's cd, and Enter on a folder goes into it");
        // browsing elsewhere in the list stops following; the chip (f) brings it back
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[d = R](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::list, d}); }}}});
        landed();
        shell_in(P + "/src");
        landed();
        const bool stayed = rt.model().pane.path == R && !hand::detail::pane_props(rt.model()).following;
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::follow, {}}); }}}});
        landed();
        ok(stayed && rt.model().pane.path == P + "/src" && hand::detail::pane_props(rt.model()).following,
           "files.view list: browsing away stops following (a cd doesn't yank you back); the follow chip brings it back");
        // the switch in the panel itself (v): back to the tree -- its top is the workspace, the shell's folder revealed
        rt.send(App::Msg{App::PaneOp{FilePaneOp{[](FilePaneState& s) { s.out.push_back({FilePaneAction::Kind::layout, "tree"}); }}}});
        landed();
        ok(rt.model().cfg.files_tree && rt.model().pane.path == P && rt.model().pane.ui.expanded.count(P + "/src"),
           ("v / the tree button: back to the tree, at the workspace's top with the shell's folder open (" + rt.model().pane.path + ")").c_str());
        {
            const auto pp = hand::detail::pane_props(rt.model());
            const auto rows = file_pane_rows(pp, rt.model().pane.ui);
            ok(!rows.empty() && pp.tree, "...and the tree shows as one from the start (root row, every folder with its chevron)");
        }
        rt.send(App::Msg{E{[](App::Model& m) { m.cfg.files_tree = true; }}});
        fs::remove_all(proj, ec);
    }

    for (std::size_t i = rt.model().tab_count(); i-- > 0;)   // whatever editor tabs a failed check left: closed
        if (rt.model().tab_count() > 1 && rt.model().at(i).file) rt.send(App::Msg{App::CloseTab{TabIndex{i}, Confirm::given}});
    rt.send(App::Msg{E{[](App::Model& m) { m.cfg.demo = true; }}});
    rt.send(App::Msg{App::TogglePane{}});
    if (rt.model().pane.open) rt.send(App::Msg{App::TogglePane{}});
    for (int i = 0; i < 4; ++i) rt.tick();
    fs::remove_all(root, ec);
}

}  // namespace hand::cli::checks

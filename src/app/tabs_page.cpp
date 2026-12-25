// hand::App — the tabs page (ctrl+shift+l): every tab that runs, wherever
// it is shown.
//
// A tab is a program that runs in a keeper: this computer's, or a place's
// (a machine this one reaches by ssh). A window shows it or none does; the
// program runs on either way. The page lists them all, by machine, each
// with where it is shown now -- this window, another window, the
// background, another computer -- and enter goes to it or has it here:
// asked for when a window has it, never taken.
//
// What it knows is what the keepers say: each one's listing (KeptNews),
// the places (PlaceNews) and the tabs lent out (LentNews). The other
// computer's page says the same of the same tabs, from its side.

#include "detail.hpp"
#include "fx/fx.hpp"

#include <algorithm>
#include <cctype>

namespace hand {

using namespace mayag;
using namespace hand::detail;
using mayag::dsl::Toast;

namespace detail {

std::string TabRow::state(std::size_t tabs) const {
    switch (where) {
        case Where::here: return tabs > 1 ? "in this window \u00B7 tab " + std::to_string(index + 1) : std::string{"in this window"};
        case Where::window: return "in another window";
        case Where::background: return machine.empty() ? "in the background" : "in the background there";
        case Where::lent:
        case Where::third: return by.empty() ? std::string{"on another computer"} : "on " + by;
        case Where::there: return "in a window there";
        case Where::stuck: return "in a window there \u00B7 hand there is older, it cannot hand it over";
        case Where::offline: return "runs on there";
        case Where::unlinked: return by.empty() ? std::string{"not linked \u00B7 its tabs are not listed"} : by;
    }
    return {};
}

std::string TabRow::verb() const {
    switch (where) {
        case Where::here: return "go to";
        case Where::background: return "open";
        case Where::lent: return "bring back";
        case Where::window:
        case Where::there:
        case Where::third: return "bring here";
        case Where::unlinked: return by.empty() ? std::string{"link"} : std::string{};
        case Where::stuck:
        case Where::offline: return {};
    }
    return {};
}

namespace {

std::string leaf_name(const std::string& title, const std::string& program, const std::string& cwd) {
    std::string s = !title.empty() ? title : !program.empty() ? program : cwd.substr(cwd.find_last_of('/') + 1);
    return s.empty() ? std::string{"shell"} : s;
}

bool has(std::string_view hay, std::string_view needle) {
    return std::ranges::search(hay, needle, [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
           }).begin() != hay.end() || needle.empty();
}

constexpr double kPrinting = 2.5;   ///< a tab seen to print is marked so for this long (s)
constexpr double kEnding = 8.0;     ///< a tab asked to end says so this long at most (s): then it is as it is listed
constexpr auto kArmed = std::chrono::seconds(3);   ///< del, and del again within this, ends a tab

/// A line as a row says it: runs of blanks closed up, the ends trimmed, at most `max`
/// bytes (cut between characters).
std::string one_line(std::string_view s, std::size_t max = 200) {
    std::string out;
    for (const char ch : s) {
        const bool blank = ch == ' ' || ch == '\t';
        if (blank && (out.empty() || out.back() == ' ')) continue;
        if (!blank && (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f)) continue;
        out += blank ? ' ' : ch;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() > max) {
        std::size_t n = max;
        while (n > 0 && (static_cast<unsigned char>(out[n]) & 0xC0) == 0x80) --n;
        out.resize(n);
    }
    return out;
}

/// The last line of `text` (a screen's lines) that has `needle`, as a row says it,
/// from a little before the find when the line is long. "": none has it.
std::string line_with(std::string_view text, std::string_view needle) {
    std::string found;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t nl = std::min(text.find('\n', at), text.size());
        const std::string_view line = text.substr(at, nl - at);
        at = nl + 1;
        if (!has(line, needle)) continue;
        const std::string l = one_line(line, 4096);
        const auto hit = std::ranges::search(l, needle, [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        });
        std::size_t from = static_cast<std::size_t>(hit.begin() - l.begin());
        from = from > 24 ? from - 16 : 0;
        while (from > 0 && (static_cast<unsigned char>(l[from]) & 0xC0) == 0x80) --from;
        found = (from > 0 ? "\u2026" : "") + one_line(std::string_view{l}.substr(from));
    }
    return found;
}

/// What a row says of a screen: its last line that says something -- a line with
/// fewer than two letters or digits (a bare prompt) gives way to the one above it.
std::string tail_of(std::string_view text) {
    std::string best;
    std::size_t end = text.size();
    while (end > 0) {
        const std::size_t nl = text.rfind('\n', end - 1);
        const std::size_t from = nl == std::string_view::npos ? 0 : nl + 1;
        const std::string line = one_line(text.substr(from, end - from));
        end = nl == std::string_view::npos ? 0 : nl;
        if (line.empty()) continue;
        if (best.empty()) best = line;
        if (std::ranges::count_if(line, [](unsigned char ch) { return std::isalnum(ch) != 0 || ch >= 0xC0; }) >= 2) return line;
    }
    return best;
}

}  // namespace

std::vector<TabRow> tab_rows(const Model& m) {
    using W = TabRow::Where;
    std::vector<TabRow> out;
    // this window's panes, in the strip's order
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        const auto add = [&](const Session& se) {
            if (se.page()) return;
            TabRow r{.machine = !se.place.empty() ? se.place : se.remote ? se.remote->alias : std::string{},
                     .address = se.kept_address, .tab = se.kept_tab, .sid = se.sid, .index = i,
                     .name = !se.name.empty() ? se.name : !se.title.empty() ? se.title : fg_process(se),
                     .folder = se.term ? (se.place.empty() && !se.remote ? short_path(m, se.term->cwd()) : se.term->cwd()) : std::string{},
                     .program = fg_process(se)};
            if (r.name.empty()) r.name = "shell";
            if (taken_elsewhere(m, se)) {
                const std::string at = shown_where(m, se);
                r.where = at == "in another window" ? W::window : se.lent ? W::lent : at == "in a window there" ? W::there : W::third;
                if (at.starts_with("on ") && at != "on another computer") r.by = at.substr(3);
            }
            out.push_back(std::move(r));
        };
        add(m.at(i));
        for (const Session& p : m.at(i).panes) add(p);
    }
    // what the keepers hold besides: other windows', the background's, other computers'
    for (const auto& [address, rows] : m.ssh.listed)
        for (const kept::Row& k : rows) {
            bool mine = false;   // a pane here has it, or is taking it
            m.each_session([&](const Session& se) {
                mine = mine || (se.kept_tab == k.id && se.kept_address == address) ||
                       (se.launch && se.launch->adopt == k.id && (se.launch->keep_address == address || se.kept_address == address));
            });
            if (mine) continue;
            // one machine linked under two names: its tabs are listed once, under the first
            if (const auto p = m.ssh.places.find(k.place); !k.place.empty() && p != m.ssh.places.end() && !p->second.now.same.empty() && m.ssh.places.contains(p->second.now.same)) continue;
            TabRow r{.machine = k.place, .address = address, .tab = k.id, .name = leaf_name(k.title, k.program, k.cwd),
                     .folder = k.place.empty() ? short_path(m, k.cwd) : k.cwd, .program = k.program, .title = k.title,
                     .where = k.shown ? W::window : W::background};
            if (k.place.empty()) {
                if (const auto o = m.ssh.out.find(address); o != m.ssh.out.end())
                    if (const auto t = std::ranges::find_if(o->second, [&](const kept::PlaceNow::Open& x) { return x.tab == k.id; }); t != o->second.end()) {
                        r.where = W::lent;
                        r.by = t->by;
                    }
            } else if (const auto p = m.ssh.places.find(k.place); p != m.ssh.places.end() && p->second.now.address == address) {
                const kept::PlaceNow& now = p->second.now;
                if (now.state != kept::PlaceNow::State::up) {
                    r.where = W::offline;   // (its link is down: nothing of it can be had now)
                } else if (std::ranges::find(now.elsewhere, k.id) != now.elsewhere.end()) {
                    const auto t = std::ranges::find_if(now.open, [&](const kept::PlaceNow::Open& x) { return x.tab == k.id; });
                    r.where = t == now.open.end() ? W::stuck : t->by.empty() ? W::there : W::third;
                    if (t != now.open.end()) r.by = t->by;
                }
            }
            out.push_back(std::move(r));
        }
    // machines this one has been to and has no link to now: one row each, which links it
    // (its keeper is reached, and its tabs are listed here). One never connected to from
    // hand is listed once its name is typed: a book is mostly machines with no tabs to show
    if (m.cfg.tabs_keep && m.cfg.ssh_keep_there && m.env.keeper)
        for (const Host& h : m.ssh.book.hosts) {
            if (!h.command.empty() || !h.forwards.empty() || h.user == "git" || h.alias.find_first_of("*?!") != std::string::npos) continue;
            if (const std::string& f = m.ssh.tabs_page.filter; h.uses <= 0 && !h.pinned && (f.size() < 2 || !has(h.alias, f))) continue;
            if (m.ssh.places.contains(h.alias) && !m.ssh.linking.contains(h.alias)) continue;   // linked: its tabs are its rows (none: nothing runs there)
            if (std::ranges::any_of(out, [&](const TabRow& r) { return r.machine == h.alias; })) continue;
            const auto no = m.ssh.not_there.find(h.alias);
            out.push_back(TabRow{.machine = h.alias, .name = h.alias,
                                 .folder = (h.user.empty() ? std::string{} : h.user + "@") + (h.hostname.empty() ? h.alias : h.hostname),
                                 .where = W::unlinked,
                                 .by = m.ssh.linking.contains(h.alias)      ? std::string{"linking\u2026"}
                                       : m.ssh.installing.contains(h.alias) ? std::string{"putting hand there\u2026"}
                                       : no != m.ssh.not_there.end()        ? "no tabs there \u00B7 " + no->second
                                                                            : std::string{}});
        }
    // what each shows now (TabGlance), and narrowed by what was typed: a name, a folder, a
    // machine, a state -- or a word on its screen, and then its row says that line
    {
        const std::string& f = m.ssh.tabs_page.filter;
        const double now = link_clock(m);
        std::vector<TabRow> kept_rows;
        kept_rows.reserve(out.size());
        for (TabRow& r : out) {
            const auto g = r.tab != 0 ? m.ssh.tabs_page.glances.find({r.address, r.tab}) : m.ssh.tabs_page.glances.end();
            if (g != m.ssh.tabs_page.glances.end()) {
                r.tail = g->second.tail;
                r.printing = now - g->second.printed < kPrinting;
            }
            if (!f.empty() && !has(r.name, f) && !has(r.folder, f) && !has(r.machine, f) && !has(r.program, f) && !has(r.state(m.tab_count()), f)) {
                if (g == m.ssh.tabs_page.glances.end() || f.size() < 2) continue;
                std::string line = line_with(g->second.text, f);
                if (line.empty()) continue;
                r.tail = std::move(line);
                r.found = true;
            }
            kept_rows.push_back(std::move(r));
        }
        out = std::move(kept_rows);
    }
    // this computer first, then each machine; in one, this window's first (in strip order)
    const auto rank = [](const TabRow& r) {
        switch (r.where) {
            case W::here: return 0;
            case W::window: return 1;
            case W::there: return 2;
            case W::third:
            case W::lent: return 3;
            case W::background: return 4;
            case W::stuck:
            case W::offline: return 5;
            case W::unlinked: return 6;
        }
        return 6;
    };
    std::ranges::stable_sort(out, [&](const TabRow& a, const TabRow& b) {
        // (machines with nothing but a link to make: after those with tabs)
        if ((a.where == W::unlinked) != (b.where == W::unlinked) && a.machine != b.machine) return b.where == W::unlinked;
        if (a.machine != b.machine) return a.machine.empty() || (!b.machine.empty() && a.machine < b.machine);
        const bool am = a.sid != kNoSession, bm = b.sid != kNoSession;
        if (am != bm) return am;
        return !am && rank(a) < rank(b);
    });
    for (std::size_t i = 0; i < out.size(); ++i) out[i].head = i == 0 || out[i].machine != out[i - 1].machine;
    // what was asked of them on the page: marked, about to be ended, being ended
    if (const auto& pg = m.ssh.tabs_page; !pg.marks.empty() || !pg.armed.empty() || !pg.ending.empty()) {
        const double now = link_clock(m);
        for (TabRow& r : out) {
            if (r.where == W::unlinked) continue;
            const auto k = r.key();
            r.marked = std::ranges::find(pg.marks, k) != pg.marks.end();
            r.armed = std::ranges::find(pg.armed, k) != pg.armed.end();
            r.ending = std::ranges::any_of(pg.ending, [&](const auto& e) { return e.first == k && now - e.second < kEnding; });
        }
    }
    return out;
}

TabsSizes tabs_sizes(const mayag::Theme& t) {
    const float text = t.type_at(t.font_size, mayag::Tier::small);
    return {.text = text, .row = std::round(text * 2.5f), .head = std::round(text * 3.1f)};
}

namespace {
/// Where row `i` starts in the list: above it the rows before, and the line of each machine
/// but the first (the machine at the top has its line over the list, not in it).
float row_top(const TabsSizes& z, const std::vector<TabRow>& rows, std::size_t i) {
    float y = static_cast<float>(i) * z.row;
    for (std::size_t k = 1; k <= i && k < rows.size(); ++k) y += rows[k].head ? z.head : 0.0f;
    return y;
}
/// The list scrolled as little as brings the selected row in.
void reveal(Model& m, const std::vector<TabRow>& rows) {
    auto& pg = m.ssh.tabs_page;
    if (rows.empty() || pg.scroll.viewport.y <= 0.0f) return;
    const TabsSizes z = tabs_sizes(App::theme(m));
    const float top = row_top(z, rows, static_cast<std::size_t>(std::clamp(pg.sel, 0, static_cast<int>(rows.size()) - 1)));
    const float low = top + z.row * 1.5f - pg.scroll.viewport.y;   // (half a row more shows that it goes on)
    float& y = pg.scroll.offset.y;   // (the layout holds it to what there is)
    y = std::max(std::clamp(y, low, std::max(top, low)), 0.0f);
}
}  // namespace

KeepSelected::KeepSelected(Model& m) : m_(m) {
    bool page = false;
    for (std::size_t i = 0; i < m.tab_count(); ++i) page = page || m.at(i).tabs_page;
    if (!page) return;
    const std::vector<TabRow> rows = tab_rows(m);
    if (rows.empty()) return;
    const TabRow& r = rows[static_cast<std::size_t>(std::clamp(m.ssh.tabs_page.sel, 0, static_cast<int>(rows.size()) - 1))];
    on_ = true;
    sid_ = r.sid;
    tab_ = r.tab;
    address_ = r.address;
    machine_ = r.machine;
    top_ = row_top(tabs_sizes(App::theme(m)), rows, static_cast<std::size_t>(&r - rows.data()));
}

KeepSelected::~KeepSelected() {
    if (!on_) return;
    const std::vector<TabRow> rows = tab_rows(m_);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const TabRow& r = rows[i];
        const bool same = sid_ != kNoSession ? r.sid == sid_ : tab_ != 0 ? r.tab == tab_ && r.address == address_ : r.tab == 0 && r.sid == kNoSession && r.machine == machine_;
        if (same) {
            m_.ssh.tabs_page.sel = static_cast<int>(i);
            // rows came or went above it: it stays where it is on the screen (scrolled to the top, the list does)
            float& y = m_.ssh.tabs_page.scroll.offset.y;
            if (y > 0.0f) y = std::max(y + row_top(tabs_sizes(App::theme(m_)), rows, i) - top_, 0.0f);
            return;
        }
    }
    // (it is gone: the line it was on, as far as there is one)
    m_.ssh.tabs_page.sel = rows.empty() ? 0 : std::clamp(m_.ssh.tabs_page.sel, 0, static_cast<int>(rows.size()) - 1);
}

std::optional<LookAt> look_target(const Model& m) {
    if (!m.tab().tabs_page || !m.env.keeper || m.cfg.demo || !m.cfg.tabs_preview) return std::nullopt;
    const std::vector<TabRow> rows = tab_rows(m);
    if (rows.empty()) return std::nullopt;
    const TabRow& r = rows[static_cast<std::size_t>(std::clamp(m.ssh.tabs_page.sel, 0, static_cast<int>(rows.size()) - 1))];
    using W = TabRow::Where;
    if (r.tab == 0 || r.where == W::here || r.where == W::unlinked || r.where == W::offline) return std::nullopt;
    return LookAt{r.address, r.tab};
}

std::vector<LookAt> mirror_targets(const Model& m) {
    std::vector<LookAt> out;
    if (!m.cfg.tabs_mirror || !m.env.keeper || m.cfg.demo) return out;
    const auto add = [&](const Session& se) {
        // (a place whose link is down has nothing to say of it: its own card is up)
        if (se.page() || se.kept_tab == 0 || !taken_elsewhere(m, se) || lent_free(m, se) || place_down(m, se) != nullptr) return;
        if (LookAt at{se.kept_address, se.kept_tab}; std::ranges::find(out, at) == out.end()) out.push_back(std::move(at));
    };
    add(m.tab());
    for (const Session& p : m.tab().panes) add(p);
    return out;
}

}  // namespace detail

/// What a tab shows now, from its keeper: what its row says, and what typing finds it by.
App::Cmd App::update(Model& m, TabGlance g) {
    const KeepSelected hold{m};   // (a row found by its screen may go as that screen changes)
    auto& all = m.ssh.tabs_page.glances;
    constexpr std::size_t kMaxGlances = 1024, kMaxText = 64u << 10;
    const std::pair<std::string, std::uint64_t> key{g.address, g.tab};
    auto it = all.find(key);
    if (it == all.end()) {
        if (all.size() >= kMaxGlances) return {};
        it = all.emplace(key, SshModel::TabsPage::Glance{}).first;
    } else if (g.at != it->second.at && !g.text.empty()) {
        it->second.printed = link_clock(m);   // (not the first glance: that one says what it shows, not that it prints)
    }
    if (g.text.size() > kMaxText) g.text.resize(kMaxText);
    it->second.at = g.at;
    it->second.tail = g.full ? std::string{} : tail_of(g.text);
    it->second.text = std::move(g.text);
    return {};
}

namespace detail {

mayag::dsl::TermGrid cut_grid(const mayag::dsl::TermGrid& g, int vc, int vr) {
    mayag::dsl::TermGrid cut;
    const int nrows = std::min(g.rows, static_cast<int>(g.lines.size()));
    vc = std::clamp(vc, 1, std::max(g.cols, 1));
    vr = std::clamp(vr, 1, std::max(g.rows, 1));
    const int r0 = g.cursor_visible && g.cursor_row >= vr ? std::min(g.cursor_row - vr + 1, std::max(nrows - vr, 0)) : 0;
    cut.cols = vc;
    cut.rows = vr;
    cut.cursor_shape = g.cursor_shape;
    cut.cursor_row = g.cursor_row - r0;
    cut.cursor_col = g.cursor_col;
    cut.cursor_visible = g.cursor_visible && cut.cursor_row >= 0 && cut.cursor_row < vr && cut.cursor_col < vc;
    cut.lines.resize(static_cast<std::size_t>(vr));
    for (int i = 0; i < vr && r0 + i < nrows; ++i) {
        const auto& from = g.lines[static_cast<std::size_t>(r0 + i)];
        auto& to = cut.lines[static_cast<std::size_t>(i)];
        to.cells.assign(from.cells.begin(), from.cells.begin() + std::min<std::ptrdiff_t>(vc, static_cast<std::ptrdiff_t>(from.cells.size())));
        to.version = from.version;
        to.blinks = from.blinks;
    }
    return cut;
}

}  // namespace detail

/// A tab's screen, from its keeper (a look: nothing is taken). The tabs page's
/// preview, when it is the selected row's -- one for a row the keys have left
/// since is dropped -- and the live picture of a tab of this window that
/// another window shows now (tabs.mirror).
App::Cmd App::update(Model& m, TabLook l) {
    std::shared_ptr<const mayag::dsl::TermGrid> grid;
    if (!l.pack.empty()) {
        // its own word on its size first: unpacking sizes a screen to it, and it came from
        // another program (another machine's, through two keepers)
        constexpr int kWide = 1000, kTall = 400;
        if (Term::pack_size(l.pack) != std::pair{l.cols, l.rows} || l.cols < 2 || l.rows < 1) {
            l.why = "its screen could not be read";
        } else if (l.cols > kWide || l.rows > kTall) {
            l.why = "its screen is too big to preview";
        } else {
            try {   // (another machine's bytes: whatever is wrong with them costs this preview, not the window)
                Term t(l.cols, l.rows, m.palette, 0);
                if (t.unpack(l.pack)) {
                    mayag::dsl::TermGrid g = t.snapshot();
                    // its rows' versions are this short-lived Term's: the next look's Term may count
                    // the same ones for other cells, so the view hashes the cells instead
                    for (auto& line : g.lines) line.version = 0;
                    grid = std::make_shared<const mayag::dsl::TermGrid>(std::move(g));
                } else {
                    l.why = "its screen could not be read";
                }
            } catch (const std::exception&) {
                grid.reset();
                l.why = "its screen could not be read";
            }
        }
    }
    // a pane here whose tab another window shows: this is what it shows there now, cut to
    // the pane around its cursor (none to show: the last one stays)
    if (grid && m.cfg.tabs_mirror)
        m.each_session([&](Session& se) {
            if (se.kept_tab != l.tab || se.kept_address != l.address || !se.term || !taken_elsewhere(m, se)) return;
            const int vc = std::min(se.term->cols(), grid->cols), vr = std::min(se.term->rows(), grid->rows);
            se.mirror = vc < grid->cols || vr < grid->rows ? std::make_shared<const mayag::dsl::TermGrid>(cut_grid(*grid, vc, vr)) : grid;
            se.mirror_cols = grid->cols;
            se.mirror_rows = grid->rows;
        });
    if (!m.tab().tabs_page) return {};
    const std::vector<TabRow> rows = tab_rows(m);
    if (rows.empty()) return {};
    const TabRow& r = rows[static_cast<std::size_t>(std::clamp(m.ssh.tabs_page.sel, 0, static_cast<int>(rows.size()) - 1))];
    if (r.tab != l.tab || r.address != l.address) return {};
    auto& looks = m.ssh.tabs_page.looks;
    const auto was = std::ranges::find_if(looks, [&](const auto& k) { return k.tab == l.tab && k.address == l.address; });
    // (why there is none now: the last screen stays under the word, a still)
    if (!grid && was != looks.end() && was->grid) {
        was->why = std::move(l.why);
        return {};
    }
    if (was != looks.end()) looks.erase(was);
    if (looks.size() >= SshModel::TabsPage::kLooks) looks.erase(looks.begin());
    looks.push_back(SshModel::TabsPage::Look{.address = std::move(l.address), .tab = l.tab, .grid = std::move(grid), .why = std::move(l.why)});
    return {};
}

namespace {

std::optional<std::size_t> tabs_tab(const Model& m) {
    for (std::size_t i = 0; i < m.tab_count(); ++i)
        if (m.at(i).tabs_page) return i;
    return std::nullopt;
}

}  // namespace

/// ctrl+shift+l: the tabs page -- opened beside you, brought to the front if
/// it is open elsewhere, closed when you are on it. Like the hosts.
App::Cmd App::update(Model& m, ToggleTabs) {
    if (m.dialog.ask.has_value()) return {};
    auto& pg = m.ssh.tabs_page;
    // start on the tab you came from
    const SessionId from = m.tab().sid;
    pg.filter.clear();
    pg.marks.clear();
    pg.armed.clear();
    const auto on_from = [&] {
        const auto rows = tab_rows(m);
        pg.sel = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].sid == from) pg.sel = static_cast<int>(i);
        reveal(m, rows);
    };
    if (const auto at = tabs_tab(m)) {
        if (*at == m.active()) return update(m, CloseTab{TabIndex{*at}, Confirm::given});   // on it: done
        on_from();
        m.strip.switch_dir = *at > m.active() ? 1 : -1;
        activate(m, *at);
        m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
        fit(m);
        return SetTitle{"Tabs"};
    }
    on_from();
    Session se;
    se.sid = m.session_ids.next();
    se.opened_at = m.time;
    se.term = std::make_shared<Term>(2, 1, m.palette, 0, m.env.entropy ^ se.sid.get());   // a blank screen for every "active tab" query
    se.title = "Tabs";
    se.tabs_page = true;
    const bool first_split = m.tab_count() == 1 && !m.cfg.strip_always();
    const std::size_t idx = m.tabs.insert(m.active() + 1, std::move(se));
    m.strip.switch_dir = 1;
    activate(m, idx);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    if (first_split && !m.cfg.motion) m.strip.t = 1.0f;
    fit(m);
    return SetTitle{"Tabs"};
}

App::Cmd App::update(Model& m, KeptNews n) {
    const KeepSelected hold{m};
    // (what a tab that went showed goes with it)
    std::erase_if(m.ssh.tabs_page.glances, [&](const auto& g) {
        return g.first.first == n.address && std::ranges::none_of(n.rows, [&](const kept::Row& r) { return r.id == g.first.second; });
    });
    if (n.rows.empty()) m.ssh.listed.erase(n.address);
    else m.ssh.listed[n.address] = std::move(n.rows);
    return gather_tabs(m);
}

App::Cmd detail::gather_tabs(Model& m, bool force) {
    if (!m.ssh.gather_keys.empty()) {   // a window for chosen tabs (hand --tab): each as enter on its row would have it
        if (!m.first_launch || m.tab_count() == 0) return {};
        m.ssh.tabs_page.filter.clear();
        const auto row_of = [&](const SshModel::TabsPage::Key& k) -> std::optional<int> {
            const std::vector<TabRow> rows = tab_rows(m);
            for (std::size_t i = 0; i < rows.size(); ++i)
                if (rows[i].sid == kNoSession && rows[i].tab == k.tab && rows[i].address == k.address && !rows[i].verb().empty()) return static_cast<int>(i);
            return std::nullopt;
        };
        if (!force && !std::ranges::all_of(m.ssh.gather_keys, [&](const auto& k) { return row_of(k).has_value(); })) return {};   // (not all listed yet)
        const std::vector<SshModel::TabsPage::Key> keys = std::exchange(m.ssh.gather_keys, {});
        const SessionId home = m.at(0).sid;
        const std::size_t before = m.tab_count();
        std::vector<App::Cmd> cmds;
        for (const auto& k : keys)
            if (const auto at = row_of(k)) cmds.push_back(App::update(m, App::TabsNav{.to = *at, .go = true}));
        if (m.tab_count() == before) return App::Cmd::batch(std::move(cmds));
        m.first_launch.reset();
        if (const auto i = m.tab_of(home); i && !m.at(*i).pty && !m.at(*i).launch) cmds.push_back(App::update(m, App::CloseTab{TabIndex{*i}, Confirm::given}));
        if (m.tab_count() > 1 && m.active() != 0) {   // the first of them in front
            activate(m, 0);
            App::fit(m);
            cmds.push_back(App::Cmd{SetTitle{m.tab().title}});
        }
        return App::Cmd::batch(std::move(cmds));
    }
    if (m.ssh.gather.empty() || !m.first_launch || m.tab_count() == 0) return {};
    // its keeper's word on it: up, and what runs there listed
    const auto p = m.ssh.places.find(m.ssh.gather);
    if (p == m.ssh.places.end() || p->second.now.state != kept::PlaceNow::State::up) return {};
    const auto l = m.ssh.listed.find(p->second.now.address);
    const bool listed = l != m.ssh.listed.end() && std::ranges::any_of(l->second, [&](const kept::Row& r) { return r.place == m.ssh.gather; });
    if (!listed) return {};   // (none there: the window's own wait says so, and it gets a shell)
    const std::string machine = std::exchange(m.ssh.gather, std::string{});
    m.ssh.tabs_page.filter.clear();
    const std::vector<TabRow> rows = tab_rows(m);
    const auto at = std::ranges::find_if(rows, [&](const TabRow& r) { return r.machine == machine; });
    if (at == rows.end()) return {};
    const SessionId home = m.at(0).sid;
    const std::size_t before = m.tab_count();
    App::Cmd opened = App::update(m, App::TabsNav{.to = static_cast<int>(at - rows.begin()), .all = true});
    if (m.tab_count() == before) return opened;   // nothing of it can be had now: the wait gives the window its shell, and says so
    // they are here: the tab the window opened with (it never ran anything) makes way
    m.first_launch.reset();
    App::Cmd gone;
    if (const auto i = m.tab_of(home); i && !m.at(*i).pty && !m.at(*i).launch) gone = App::update(m, App::CloseTab{TabIndex{*i}, Confirm::given});
    return App::Cmd::batch(std::move(opened), std::move(gone));
}

App::Cmd App::update(Model& m, TabsNav n) {
    auto& pg = m.ssh.tabs_page;
    pg.armed.clear();   // (the keys moved on: an end asked for once is not waiting any more)
    if (n.clear) pg.filter.clear();
    if (n.erase && !pg.filter.empty()) {
        do pg.filter.pop_back();   // a whole character (UTF-8)
        while (!pg.filter.empty() && (static_cast<unsigned char>(pg.filter.back()) & 0xC0) == 0x80);
    }
    if (!n.type.empty() && pg.filter.size() < 64) pg.filter += n.type;
    const std::vector<TabRow> rows = tab_rows(m);
    const int last = static_cast<int>(rows.size()) - 1;
    if (n.clear || n.erase || !n.type.empty()) pg.sel = 0;
    if (n.to >= 0) pg.sel = n.to;
    pg.sel = last < 0 ? 0 : std::clamp(pg.sel + n.by, 0, last);
    if (!n.hover) reveal(m, rows);
    if (!(n.go || n.all || n.window) || last < 0) return {};
    // enter, with tabs marked: each of them as enter on its row would have it, the first in front
    if (n.go && n.to < 0 && std::ranges::any_of(rows, &TabRow::marked)) {
        std::vector<SshModel::TabsPage::Key> keys;
        for (const TabRow& k : rows)
            if (k.marked && !k.verb().empty()) keys.push_back(k.key());
        pg.marks.clear();
        std::vector<Cmd> cmds;
        SessionId lead = kNoSession;
        for (const auto& key : keys) {
            const std::vector<TabRow> now = tab_rows(m);
            const auto at = std::ranges::find_if(now, [&](const TabRow& k) { return k.key() == key; });
            if (at == now.end()) continue;
            cmds.push_back(update(m, TabsNav{.to = static_cast<int>(at - now.begin()), .go = true}));
            if (lead == kNoSession && !m.tab().page()) lead = m.tab().sid;
        }
        if (const auto i = lead != kNoSession ? m.tab_of(lead) : std::nullopt; i && *i != m.active()) {
            activate(m, *i);
            fit(m);
            cmds.push_back(Cmd{SetTitle{m.tab().title}});
        }
        return Cmd::batch(std::move(cmds));
    }
    const TabRow r = rows[static_cast<std::size_t>(pg.sel)];
    using W = TabRow::Where;
    // chosen: the page has done its work and goes (ctrl+shift+l has it back) --
    // unless the choice left you on it (asked of another computer: its answer comes here)
    const auto done = [&](Cmd c) {
        const auto page = tabs_tab(m);
        if (!page || *page == m.active()) return c;
        return Cmd::batch(update(m, CloseTab{TabIndex{*page}, Confirm::given}), std::move(c));
    };
    if (r.where == W::unlinked) return r.by.empty() ? update(m, LinkPlace{r.machine}) : Cmd{};
    if (n.window) {   // that machine's tabs, in a window of their own (hand --tabs-of): it asks for the ones shown here
        if (m.cfg.demo || r.machine.empty()) return {};
        const auto p = m.ssh.places.find(r.machine);
        if (p == m.ssh.places.end() || p->second.now.state != kept::PlaceNow::State::up) return {};
        return done(Cmd::run(fx::new_window, r.machine));
    }
    // a tab of a keeper's that no pane here has: a pane for it, `at` tabs after the one in front
    const auto pane_for = [&](const TabRow& k, std::size_t at) {
        Session se = spawn_session(m, "");
        se.kept = true;   // (not had after all: the pane goes, and a word says why)
        se.brought = true;
        se.kept_tab = k.tab;
        se.kept_address = k.address;
        // a window has it: asked, and it lets go within moments (its screen replaces this line)
        if (k.where == W::window) (void)se.term->feed("\x1b[2m\u21C4 asking the other window for " + k.name + "\u2026\x1b[0m\r\n");
        adopt_kept(m, se, msg::KeptTab{.id = k.tab, .title = k.title, .cwd = k.machine.empty() ? std::string{} : k.folder, .program = k.program, .place = k.machine, .address = k.address},
                   Launch{.spec = {.cols = m.metrics.fit_cols, .rows = m.metrics.fit_rows}, .keep = true,
                          .keep_address = k.machine.empty() ? std::string{} : m.env.keep_address, .ask = k.where == W::window});
        (void)m.tabs.insert(m.active() + 1 + at, std::move(se));
    };
    const auto front = [&] {   // the tab after the one in front, in front
        m.strip.switch_dir = 1;
        activate(m, m.active() + 1);
        m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
        fit(m);
        return Cmd{SetTitle{m.tab().title}};
    };
    if (n.all) {   // every tab of that machine that is not in this window: each as its own row would
        if (m.cfg.demo) return {};
        std::vector<Cmd> cmds;
        std::size_t made = 0;
        bool there = false;
        for (const TabRow& k : rows) {
            if (k.machine != r.machine) continue;
            if (k.sid != kNoSession) {
                if (k.where != W::here) cmds.push_back(update(m, TakeBack{k.sid}));
                continue;
            }
            switch (k.where) {
                case W::lent: cmds.push_back(update(m, TakeHome{k.address, k.tab})); break;
                case W::there:
                case W::third: there = true; break;
                case W::window:
                case W::background: pane_for(k, made++); break;
                case W::here:
                case W::stuck:
                case W::offline:
                case W::unlinked: break;
            }
        }
        const std::size_t page = m.active();
        if (there) cmds.push_back(update(m, BringOpen{r.machine, 0}));   // (its first comes to the front)
        if (made > 0 && m.active() == page) cmds.push_back(front());
        return done(Cmd::batch(std::move(cmds)));
    }
    if (r.sid != kNoSession) {   // a pane of this window: to the front -- and, shown elsewhere, asked back
        const auto at = m.tab_of(r.sid);
        if (!at) return {};
        m.strip.switch_dir = *at > m.active() ? 1 : -1;
        activate(m, *at);
        focus_in_tab(m, *at, r.sid);
        m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
        fit(m);
        const bool here = r.where == W::here;
        Cmd back = here ? Cmd{} : update(m, TakeBack{r.sid});
        Cmd closed = done({});   // (the strip is one shorter: the title is read after)
        return Cmd::batch(std::move(closed), SetTitle{m.tab().title}, std::move(back));
    }
    if (m.cfg.demo) return {};
    switch (r.where) {
        case W::here:
        case W::offline:
        case W::unlinked:
        case W::stuck: return {};   // (said on its row: nothing here can have it)
        case W::lent: return done(update(m, TakeHome{r.address, r.tab}));
        case W::there:
        case W::third: return done(update(m, BringOpen{r.machine, r.tab}));
        case W::window:
        case W::background:
            pane_for(r, 0);
            return done(front());
    }
    return {};
}

/// What is done to tabs from the page without opening them: marked, ended, put in the
/// background, given a window of their own.
App::Cmd App::update(Model& m, TabsAct a) {
    using D = TabsAct::Do;
    using W = TabRow::Where;
    using Key = SshModel::TabsPage::Key;
    auto& pg = m.ssh.tabs_page;
    if (a.what == D::disarm) {
        if (a.serial == 0 || a.serial == pg.armed_serial) pg.armed.clear();
        return {};
    }
    const double now = link_clock(m);
    std::erase_if(pg.ending, [&](const auto& e) { return now - e.second >= kEnding; });
    const std::vector<TabRow> rows = tab_rows(m);
    if (rows.empty()) return {};
    const int last = static_cast<int>(rows.size()) - 1;
    const int at = std::clamp(a.row >= 0 ? a.row : pg.sel, 0, last);
    if (a.what == D::mark) {
        pg.armed.clear();
        const auto can = [](const TabRow& r) { return r.where != W::unlinked && (r.sid != kNoSession || r.tab != 0); };
        if (a.mark == -2) {
            pg.marks.clear();
        } else if (a.mark == 2) {   // all that are listed -- or, all marked already, none
            const bool all = std::ranges::all_of(rows, [&](const TabRow& r) { return !can(r) || r.marked; });
            pg.marks.clear();
            if (!all)
                for (const TabRow& r : rows)
                    if (can(r)) pg.marks.push_back(r.key());
        } else {
            const TabRow& r = rows[static_cast<std::size_t>(at)];
            if (can(r)) {
                const bool on = a.mark > 0 || (a.mark == 0 && !r.marked);
                std::erase(pg.marks, r.key());
                if (on && pg.marks.size() < 1024) pg.marks.push_back(r.key());
            }
            if (a.row < 0) pg.sel = std::clamp(pg.sel + (a.mark > 0 ? 1 : a.mark < 0 ? -1 : 0), 0, last);
            if (a.row < 0) reveal(m, rows);
        }
        return {};
    }
    // whom: all of a machine's, or the row clicked, else the marked ones, else the one the keys are on
    std::vector<TabRow> whom;
    if (a.all) {
        const std::string& machine = rows[static_cast<std::size_t>(at)].machine;
        for (const TabRow& r : rows)
            if (r.machine == machine && (!machine.empty() || r.where == W::background)) whom.push_back(r);
    } else if (a.row < 0) {
        for (const TabRow& r : rows)
            if (r.marked) whom.push_back(r);
    }
    if (whom.empty() && !a.all) whom.push_back(rows[static_cast<std::size_t>(at)]);
    const auto word = [&](std::string title, std::string body) {
        m.toast.card = Toast{.title = std::move(title), .body = std::move(body), .kind = Toast::Kind::info};
        ++m.toast.serial;
        return Cmd{};
    };
    if (a.what == D::end) {
        std::erase_if(whom, [](const TabRow& r) { return !r.endable() || r.ending; });
        if (whom.empty())
            return a.all && rows[static_cast<std::size_t>(at)].machine.empty() ? word("no tab in the background", "mark the ones to end (tab, or ctrl+a for all of them), then del")
                                                                              : word("nothing to end here", "a tab whose machine is out of reach ends once it is back");
        std::vector<Key> keys;
        for (const TabRow& r : whom) keys.push_back(r.key());
        if (pg.armed != keys) {   // asked once: said on the row, and it lapses
            pg.armed = std::move(keys);
            return Cmd::after(kArmed, Msg{TabsAct{.what = D::disarm, .serial = ++pg.armed_serial}});
        }
        const KeepSelected hold{m};   // (the rows go: the keys stay where they were)
        pg.armed.clear();
        pg.marks.clear();
        std::vector<Cmd> cmds;
        for (const TabRow& r : whom) {
            if (r.sid != kNoSession && r.where == W::here) {   // a pane of this window: closed, as its own close would
                cmds.push_back(update(m, ClosePane{r.sid, Confirm::given}));
            } else if (r.tab != 0) {   // its keeper ends it, wherever it runs and whoever shows it
                pg.ending.emplace_back(r.key(), now);
                if (!m.cfg.demo) cmds.push_back(Cmd::task(fx::end_tab, r.address, r.tab));
            }
        }
        return Cmd::batch(std::move(cmds));
    }
    pg.armed.clear();
    if (a.what == D::away) {
        std::erase_if(whom, [](const TabRow& r) { return r.sid == kNoSession || r.where != W::here; });
        if (whom.empty()) return word("already out of this window", "only a tab this window shows can be put in the background");
        const KeepSelected hold{m};
        pg.marks.clear();
        std::vector<Cmd> cmds;
        for (const TabRow& r : whom) cmds.push_back(update(m, PutAway{r.sid}));
        return Cmd::batch(std::move(cmds));
    }
    // a window of their own: it asks for them, and the windows that show them let go
    std::string picks;
    for (const TabRow& r : whom)
        if (r.tab != 0 && r.where != W::offline && r.where != W::unlinked && r.where != W::stuck) picks += r.address + "#" + std::to_string(r.tab) + "\n";
    if (picks.empty()) return word("no window for it", "a tab no keeper holds, or one out of reach, stays where it is");
    pg.marks.clear();
    if (m.cfg.demo) return {};
    return Cmd::run(fx::new_window, std::move(picks));
}

/// The wheel over the list, or its scrollbar.
App::Cmd App::update(Model& m, TabsScroll s) {
    auto& at = m.ssh.tabs_page.scroll;
    switch (s.what) {
        case TabsScroll::Do::wheel: at.scroll_by(s.wheel); break;
        case TabsScroll::Do::press: mayag::dsl::scrollbar_press(at, s.y); break;
        case TabsScroll::Do::drag: mayag::dsl::scrollbar_drag(at, s.drag); break;
    }
    return {};
}

/// A linked machine let go of: its keeper is reached no more, its tabs run on there.
App::Cmd App::update(Model& m, UnlinkPlace u) {
    if (!m.ssh.places.contains(u.place)) return {};
    std::vector<std::string> names{u.place};
    for (const auto& [name, link] : m.ssh.places)   // (its other names: the next of them would list its tabs instead)
        if (link.now.same == u.place) names.push_back(name);
    m.toast.card = Toast{.title = u.place + " is unlinked", .body = "its tabs run on there \u00B7 link it again from the tabs page", .kind = Toast::Kind::info};
    ++m.toast.serial;
    if (m.cfg.demo) return {};
    return Cmd::task(fx::unlink_place, m.env.keep_address, std::move(names));
}

/// The tabs page links a machine: its keeper is reached as a tab kept there
/// would reach it, and no tab is opened -- its tabs are listed, to be chosen.
App::Cmd App::update(Model& m, LinkPlace l) {
    const Host* h = m.ssh.book.find(l.alias);
    if (h == nullptr || m.cfg.demo || !m.ssh.linking.insert(l.alias).second) return {};
    m.ssh.not_there.erase(l.alias);   // asked again: tried again
    return Cmd::task(fx::link_place, effective_host(*h, m.ssh.book), m.ssh.book, m.env.keep_address);
}

App::Cmd App::update(Model& m, PlaceLinked d) {
    m.ssh.linking.erase(d.alias);
    if (d.ok) return {};   // (its tabs are its rows now: the keeper says them)
    m.ssh.not_there[d.alias] = d.why;
    if (d.why.find("not installed") != std::string::npos && !m.ssh.installing.contains(d.alias)) {
        // the one thing missing is hand there: offer to put this one there
        m.ssh.offer_install = d.alias;
        m.toast.card = Toast{.title = d.alias + " has no hand",
                             .body = "with hand there, its tabs are listed here and outlive every window",
                             .kind = Toast::Kind::info, .action = "install on " + d.alias};
        ++m.toast.serial;
        return {};
    }
    m.toast.card = Toast{.title = d.alias + " could not be linked", .body = d.why, .kind = Toast::Kind::warning};
    ++m.toast.serial;
    return {};
}

}  // namespace hand

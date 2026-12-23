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
            TabRow r{.machine = k.place, .address = address, .tab = k.id, .name = leaf_name(k.title, k.program, k.cwd),
                     .folder = k.place.empty() ? short_path(m, k.cwd) : k.cwd, .program = k.program,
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
    // narrowed by what was typed: a name, a folder, a machine, a state
    if (const std::string& f = m.ssh.tabs_page.filter; !f.empty())
        std::erase_if(out, [&](const TabRow& r) {
            return !has(r.name, f) && !has(r.folder, f) && !has(r.machine, f) && !has(r.program, f) && !has(r.state(m.tab_count()), f);
        });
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
        }
        return 6;
    };
    std::ranges::stable_sort(out, [&](const TabRow& a, const TabRow& b) {
        if (a.machine != b.machine) return a.machine.empty() || (!b.machine.empty() && a.machine < b.machine);
        const bool am = a.sid != kNoSession, bm = b.sid != kNoSession;
        if (am != bm) return am;
        return !am && rank(a) < rank(b);
    });
    for (std::size_t i = 0; i < out.size(); ++i) out[i].head = i == 0 || out[i].machine != out[i - 1].machine;
    return out;
}

}  // namespace detail

namespace {

std::optional<std::size_t> tabs_tab(const Model& m) {
    for (std::size_t i = 0; i < m.tab_count(); ++i)
        if (m.at(i).tabs_page) return i;
    return std::nullopt;
}

/// A tab put after the one in front, and in front.
App::Cmd front_new(Model& m, Session se) {
    (void)m.tabs.insert(m.active() + 1, std::move(se));
    m.strip.switch_dir = 1;
    activate(m, m.active() + 1);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    App::fit(m);
    return SetTitle{m.tab().title};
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
    const auto on_from = [&] {
        const auto rows = tab_rows(m);
        pg.sel = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].sid == from) pg.sel = static_cast<int>(i);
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
    if (n.rows.empty()) m.ssh.listed.erase(n.address);
    else m.ssh.listed[n.address] = std::move(n.rows);
    return {};
}

App::Cmd App::update(Model& m, TabsNav n) {
    auto& pg = m.ssh.tabs_page;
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
    if (!n.go || last < 0) return {};
    const TabRow r = rows[static_cast<std::size_t>(pg.sel)];
    using W = TabRow::Where;
    if (r.sid != kNoSession) {   // a pane of this window: to the front -- and, shown elsewhere, asked back
        const auto at = m.tab_of(r.sid);
        if (!at) return {};
        m.strip.switch_dir = *at > m.active() ? 1 : -1;
        activate(m, *at);
        focus_in_tab(m, *at, r.sid);
        m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
        fit(m);
        Cmd title = SetTitle{m.tab().title};
        return r.where == W::here ? std::move(title) : Cmd::batch(std::move(title), update(m, TakeBack{r.sid}));
    }
    if (m.cfg.demo) return {};
    switch (r.where) {
        case W::here:
        case W::offline:
        case W::stuck: return {};   // (said on its row: nothing here can have it)
        case W::lent: return update(m, TakeHome{r.address, r.tab});
        case W::there:
        case W::third: return update(m, BringOpen{r.machine, r.tab});
        case W::window:
        case W::background: {
            Session se = spawn_session(m, "");
            se.kept = true;   // (not had after all: the pane goes, and a word says why)
            se.brought = true;
            se.kept_tab = r.tab;
            se.kept_address = r.address;
            // a window has it: asked, and it lets go within moments (its screen replaces this line)
            if (r.where == W::window) (void)se.term->feed("\x1b[2m\u21C4 asking the other window for " + r.name + "\u2026\x1b[0m\r\n");
            adopt_kept(m, se, msg::KeptTab{.id = r.tab, .title = r.name, .cwd = r.machine.empty() ? std::string{} : r.folder, .program = r.program, .place = r.machine, .address = r.address},
                       Launch{.spec = {.cols = m.metrics.fit_cols, .rows = m.metrics.fit_rows}, .keep = true,
                              .keep_address = r.machine.empty() ? std::string{} : m.env.keep_address, .ask = r.where == W::window});
            return front_new(m, std::move(se));
        }
    }
    return {};
}

}  // namespace hand

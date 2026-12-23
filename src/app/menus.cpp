// hand::App — learning it in the window: the right-click menus of a pane and
// a tab, arrange mode's toolbar, and the tips shown once a run.
//
// Every action a key can do is also somewhere a click can find it, and says
// its key there: the menu and the toolbar are the manual. One table per
// surface (menu_actions, arrange_actions) feeds both the view that draws it
// and the update that runs a pick, so the two can't disagree.

#include "detail.hpp"

#include <mayag/widget/toast.hpp>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {

/// A tab as the menus name it: your name for it, the program in it, its title.
std::string tab_name(const Model& m, std::size_t i) {
    const Session& se = m.at(i);
    std::string s = !se.name.empty() ? se.name : !fg_process(se).empty() ? fg_process(se) : se.title.empty() ? "shell" : se.title;
    if (s.size() > 24) s = s.substr(0, 23) + "\u2026";
    return s;
}

/// The tab ctrl+shift+j (and arrange mode's m) brings in: the one used last, else the next.
std::optional<std::size_t> last_tab(const Model& m) {
    if (const auto t = m.tab_of(m.strip.prev); t && *t != m.active() && !m.at(*t).page()) return t;
    for (std::size_t d = 1; d < m.tab_count(); ++d) {
        const std::size_t i = (m.active() + d) % m.tab_count();
        if (!m.at(i).page()) return i;
    }
    return std::nullopt;
}

Action item(std::string label, std::string keys, msg::Any act, bool enabled = true) {
    return Action{.label = std::move(label), .keys = std::move(keys), .act = std::move(act), .enabled = enabled};
}
Action rule() { return Action{.separator = true}; }

/// The tabs put away (newest first), each brought back by a pick: a section of its own.
void away_items(const Model& m, std::vector<Action>& out) {
    if (m.away.empty()) return;
    bool first = true;
    for (auto it = m.away.rbegin(); it != m.away.rend(); ++it) {
        std::string label = it->title.empty() ? std::string{"shell"} : it->title;
        if (label.size() > 32) label = label.substr(0, 31) + "\u2026";
        if (!it->place.empty()) label += " \u00b7 on " + it->place;
        Action a = item(label, first ? chord(m, "ctrl+shift+R", "\u2303\u21e7R") : "", App::BringBack{it->serial});
        if (first) a.section = "PUT AWAY \u00b7 STILL RUNNING";
        first = false;
        out.push_back(std::move(a));
    }
    out.push_back(rule());
}

/// The tabs open in a window on a machine this one is connected to, each
/// brought here by a pick: a section per machine.
void open_items(const Model& m, std::vector<Action>& out) {
    constexpr std::size_t kShown = 6;
    for (const auto& [place, link] : m.ssh.places) {
        const auto open = open_there(m, place);
        if (open.empty()) continue;
        for (std::size_t i = 0; i < open.size() && i < kShown; ++i) {
            Action a = item("Bring here \u00b7 " + open_name(open[i]), "", App::BringOpen{place, open[i].tab});
            if (i == 0) a.section = "OPEN ON " + place;
            out.push_back(std::move(a));
        }
        if (open.size() > 1) out.push_back(item("Bring all " + std::to_string(open.size()) + " here", "", App::BringOpen{place}));
        out.push_back(rule());
    }
}

/// This machine's tabs that only another computer shows and this window has
/// no pane for: each taken back by a pick.
void out_items(const Model& m, std::vector<Action>& out) {
    constexpr std::size_t kShown = 6;
    const auto tabs = out_there(m);
    if (tabs.empty()) return;
    for (std::size_t i = 0; i < tabs.size() && i < kShown; ++i) {
        Action a = item("Take back \u00b7 " + open_name(tabs[i].second) + (tabs[i].second.by.empty() ? std::string{} : " \u00b7 from " + tabs[i].second.by), "",
                        App::TakeHome{tabs[i].first, tabs[i].second.tab});
        if (i == 0) a.section = "ON ANOTHER COMPUTER";
        out.push_back(std::move(a));
    }
    if (tabs.size() > 1) out.push_back(item("Take all " + std::to_string(tabs.size()) + " back", "", App::TakeHome{}));
    out.push_back(rule());
}

/// "Put away": only a kept pane can (its program outlives the window); else no entry.
void put_away_item(const Model& m, const Session& se, bool front, std::vector<Action>& out) {
    if (cannot_put_away(se).empty())
        out.push_back(item("Put away \u00b7 keeps running", front ? chord(m, "ctrl+shift+D", "\u2303\u21e7D") : "", App::PutAway{se.sid}));
}

/// Run one message of a table, as the update seam would (minus its drain: the seam does that).
App::Cmd run(Model& m, msg::Any a) {
    return std::visit([&](auto&& domain) -> App::Cmd {
        if constexpr (requires { App::update(m, std::move(domain)); }) {
            return App::update(m, std::move(domain));
        } else {
            return std::visit([&](auto&& leaf) -> App::Cmd { return App::update(m, std::move(leaf)); }, std::move(domain));
        }
    }, static_cast<msg::AnyBase&&>(a));
}

}  // namespace

std::string detail::chord(const Model& m, std::string_view pc, std::string_view mac) {
    return std::string{m.env.keymap == Keymap::mac ? mac : pc};
}

std::uint64_t detail::grip_id(SessionId sid) {
    return part_id("pane.grip", static_cast<std::size_t>(sid.get()));
}

void detail::teach(Model& m, Tip t) {
    const auto bit = static_cast<std::uint32_t>(t);
    if ((m.taught & bit) != 0 || !m.cfg.tips) return;
    m.taught |= bit;
    std::string title, body;
    switch (t) {
        case Tip::split:
            title = "Two panes";
            body = "Drag the handle at the top of a pane to move it. Right-click a pane for everything else.";
            break;
        case Tip::tabs:
            title = "Two tabs";
            body = "Drag a tab onto the terminal to put it side by side. Right-click a tab for more.";
            break;
    }
    m.toast.card = Toast{.title = std::move(title), .body = std::move(body), .kind = Toast::Kind::info};
    ++m.toast.serial;
}

std::vector<Action> detail::menu_actions(const Model& m) {
    std::vector<Action> out;
    if (!m.menu.open) return out;
    const auto t = m.tab_of(m.menu.sid);
    if (!t || m.at(*t).page()) return out;
    if (m.menu.kind == MenuModel::Kind::tab) {
        const std::size_t i = *t;
        const bool front = i == m.active();
        const bool can = !m.tab().page() && m.tab().term;
        if (!front) {   // into the tab in front, as a split: what dragging it down does
            Action a = item("Beside this one, side by side", "", App::JoinTab{m.at(i).sid, m.tab().sid, Dir::right}, can);
            a.section = "MOVE INTO THE TAB IN FRONT";
            out.push_back(std::move(a));
            out.push_back(item("Beside this one, stacked", "", App::JoinTab{m.at(i).sid, m.tab().sid, Dir::down}, can));
            out.push_back(rule());
        }
        Action nt = item(m.tab().remote && m.cfg.ssh_follow && front ? "New tab on " + m.tab().remote->alias : "New tab",
                         chord(m, "ctrl+shift+T", "\u2318T"), App::NewTab{});
        if (out.empty()) nt.section = tab_name(m, i);
        out.push_back(std::move(nt));
        out.push_back(item("Hosts\u2026", chord(m, "ctrl+shift+H", "\u2303\u21e7H"), App::ToggleHosts{}));
        out.push_back(item("All tabs\u2026", chord(m, "ctrl+shift+L", "\u2318\u21e7L"), App::ToggleTabs{}));
        if (!m.closed.empty()) out.push_back(item("Bring back the tab just closed", chord(m, "ctrl+shift+R", "\u2303\u21e7R"), App::UndoClose{}));
        if (front && m.split()) out.push_back(item("Arrange panes\u2026", chord(m, "ctrl+shift+A", "\u2318\u21e7A"), App::ToggleArrange{}));
        out.push_back(rule());
        open_items(m, out);
        out_items(m, out);
        away_items(m, out);
        if (m.at(i).panes.empty()) put_away_item(m, m.at(i), front, out);
        Action close = item("Close tab", front ? chord(m, "ctrl+shift+W", "\u2318W") : "", App::CloseTab{TabIndex{i}});
        close.danger = true;
        out.push_back(std::move(close));
        out.push_back(rule());
        if (m.tab_count() > 1) out.push_back(item("Tip: drag a tab onto the terminal to split", "", App::Swallow{}, false));
        else out.pop_back();
        return out;
    }
    // a pane's
    const Session& se = m.tab();
    const bool split = m.split();
    // an ssh pane: a new one beside it is on that machine too (ssh.follow)
    const std::string on = se.remote && m.cfg.ssh_follow && !se.link.dropped ? " on " + se.remote->alias : std::string{};
    if (se.link.dropped) {   // its link dropped: getting it back comes first
        Action r = item("Reconnect to " + se.remote->alias, "\u23CE", App::Reconnect{se.sid});
        r.section = "SSH";
        out.push_back(std::move(r));
        out.push_back(rule());
    } else if (place_down(m, se) != nullptr) {   // kept there, its link down: try now
        Action r = item("Reconnect to " + se.place + " now", "\u23CE", App::RetryPlace{se.place});
        r.section = "KEPT ON " + se.place;
        out.push_back(std::move(r));
        out.push_back(rule());
    } else if (taken_elsewhere(m, se)) {   // another computer's window has it: have it back
        Action r = item("Take it back from the other computer", "\u23CE", App::TakeBack{se.sid});
        r.section = se.place.empty() ? std::string{"OPEN ON ANOTHER COMPUTER"} : "KEPT ON " + se.place;
        out.push_back(std::move(r));
        int n = 0;
        m.each_session([&](const Session& s) { n += taken_elsewhere(m, s) ? 1 : 0; });
        if (n > 1) out.push_back(item("Take all " + std::to_string(n) + " back", "", App::TakeBack{}));
        out.push_back(rule());
    } else if (se.remote && se.place.empty() && m.cfg.tabs_keep && m.cfg.ssh_keep_there && m.env.keeper &&
               m.ssh.not_there.contains(se.remote->alias) && m.ssh.not_there.at(se.remote->alias).find("not installed") != std::string::npos) {
        // the one thing missing is hand there
        Action r = item("Put hand on " + se.remote->alias, "", App::InstallHand{se.remote->alias}, !m.ssh.installing.contains(se.remote->alias));
        r.section = "SSH";
        out.push_back(std::move(r));
        out.push_back(rule());
    } else if (se.remote && se.place.empty() && m.cfg.tabs_keep && m.cfg.ssh_keep_there && m.env.keeper &&
               se.remote->command.empty() && se.remote->forwards.empty() && !m.ssh.not_there.contains(se.remote->alias)) {
        // plain ssh, gone with this window: a tab kept there instead
        if (const Host* h = m.ssh.book.find(se.remote->alias)) {
            Action r = item("New tab kept on " + h->alias, "", App::ConnectHost{*h});
            r.section = "SSH";
            out.push_back(std::move(r));
            out.push_back(rule());
        }
    }
    Action a = item("Split right" + on, chord(m, "ctrl+shift+E", "\u2318D"), App::SplitPane{true});
    a.section = "PANE";
    out.push_back(std::move(a));
    out.push_back(item("Split down" + on, chord(m, "ctrl+shift+O", "\u2318\u21e7D"), App::SplitPane{false}));
    if (split) out.push_back(item(se.zoomed ? "Unzoom" : "Zoom", chord(m, "ctrl+shift+Enter", "\u2318\u21e7\u21a9"), App::ZoomPane{}));
    // where it can go
    bool first = true;
    const auto move = [&](Action x) {
        if (first) x.section = "MOVE THIS PANE";
        first = false;
        out.push_back(std::move(x));
    };
    out.push_back(rule());
    if (split) move(item("To a new tab", chord(m, "ctrl+shift+B", "\u2318\u21e7B"), App::BreakPane{se.sid}));
    for (std::size_t i = 0; i < m.tab_count() && i < 9; ++i) {
        if (i == m.active() || m.at(i).page()) continue;
        move(item("Into tab " + std::to_string(i + 1) + " \u00b7 " + tab_name(m, i),
                  chord(m, "alt+shift+" + std::to_string(i + 1), "\u2318\u21e7" + std::to_string(i + 1)),
                  App::SendPane{se.sid, TabIndex{i}}));
    }
    if (const auto l = last_tab(m))
        move(item("Bring tab " + std::to_string(*l + 1) + " in here \u00b7 " + tab_name(m, *l), chord(m, "ctrl+shift+J", "\u2318\u21e7J"),
                  App::BringTab{TabIndex{*l}}));
    if (first) out.pop_back();   // nowhere to go: no rule before nothing
    out.push_back(rule());
    if (split) out.push_back(item("Even out sizes", "", App::EqualizePanes{}));
    out.push_back(item("Arrange panes\u2026", chord(m, "ctrl+shift+A", "\u2318\u21e7A"), App::ToggleArrange{}));
    out.push_back(rule());
    out.push_back(item("Copy", chord(m, "ctrl+shift+C", "\u2318C"), App::Copy{}, se.term && se.term->has_selection()));
    out.push_back(item("Paste", chord(m, "ctrl+shift+V", "\u2318V"), App::PasteReq{}));
    out.push_back(rule());
    out.push_back(item("Hosts\u2026", chord(m, "ctrl+shift+H", "\u2303\u21e7H"), App::ToggleHosts{}));
    out.push_back(item("All tabs\u2026", chord(m, "ctrl+shift+L", "\u2318\u21e7L"), App::ToggleTabs{}));
    out.push_back(rule());
    open_items(m, out);
    out_items(m, out);
    away_items(m, out);
    put_away_item(m, se, true, out);
    Action close = split ? item("Close pane", chord(m, "ctrl+shift+W", "\u2318W"), App::ClosePane{se.sid})
                         : item("Close tab", chord(m, "ctrl+shift+W", "\u2318W"), App::CloseTab{TabIndex{m.active()}});
    close.danger = true;
    out.push_back(std::move(close));
    return out;
}

std::vector<Action> detail::arrange_actions(const Model& m) {
    std::vector<Action> out;
    const Session& se = m.tab();
    if (se.page()) return out;
    const bool split = m.split();
    const auto add = [&](std::string section, Action a) {
        a.section = std::move(section);
        out.push_back(std::move(a));
    };
    add("PANE", item("Split right", "v", App::SplitPane{true}));
    add("", item("Split down", "s", App::SplitPane{false}));
    add("", item(se.zoomed ? "Unzoom" : "Zoom", "z", App::ZoomPane{}, split));
    add("", item("To new tab", "b", App::BreakPane{se.sid}, split));
    Action close = item("Close", "x", split ? msg::Any{App::ClosePane{se.sid}} : msg::Any{App::CloseTab{TabIndex{m.active()}}});
    close.danger = true;
    add("", std::move(close));
    add("LAYOUT", item("Even", "=", App::EqualizePanes{}, split));
    add("", item("Rotate", "r", App::RotatePanes{Step::forward}, split));
    add("", item("Flip", "f", App::FlipSplit{}, split));
    if (m.tab_count() > 1) {
        bool first = true;
        for (std::size_t i = 0; i < m.tab_count() && i < 9; ++i) {
            if (i == m.active() || m.at(i).page()) continue;
            add(first ? "SEND PANE TO TAB" : "", item(std::to_string(i + 1) + " " + tab_name(m, i), std::to_string(i + 1),
                                                       App::SendPane{se.sid, TabIndex{i}}));
            first = false;
        }
        if (const auto l = last_tab(m)) add("", item("Bring " + std::to_string(*l + 1) + " here", "m", App::BringTab{TabIndex{*l}}));
    }
    add("", item("Done", "esc", App::ToggleArrange{}));
    return out;
}

// ── messages ─────────────────────────────────────────────────────────────────

App::Cmd App::update(Model& m, MenuOpen o) {
    const auto t = m.tab_of(o.sid);
    if (!t || m.at(*t).page() || modal_open(m)) return {};
    Cmd c;
    if (o.kind == MenuModel::Kind::pane && o.sid != m.tab().sid && *t == m.active()) c = update(m, FocusPane{o.sid});
    m.menu = MenuModel{.open = true, .kind = o.kind, .sid = o.kind == MenuModel::Kind::pane ? m.tab().sid : o.sid, .at = o.at};
    return c;
}

App::Cmd App::update(Model& m, MenuPick p) {
    std::vector<Action> acts = menu_actions(m);
    m.menu.open = false;
    if (p.item >= acts.size() || !acts[p.item].act || !acts[p.item].enabled) return {};
    return run(m, std::move(*acts[p.item].act));
}

App::Cmd App::update(Model& m, MenuClose) {
    m.menu.open = false;
    return {};
}

App::Cmd App::update(Model& m, ArrangePick p) {
    std::vector<Action> acts = arrange_actions(m);
    if (p.item >= acts.size() || !acts[p.item].act || !acts[p.item].enabled) return {};
    return run(m, std::move(*acts[p.item].act));
}

}  // namespace hand

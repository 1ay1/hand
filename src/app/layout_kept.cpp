// hand::App — the window's layout, kept by the keeper (THP `layout`).
//
// tmux keeps your windows and panes; closing hand must not lose them either.
// Once a second, if it changed, the window gives the keeper its layout: the
// tabs in order, each one's split tree with the keeper's tab at every leaf,
// the ratios, which pane is focused, which tab is in front. The next window
// reads it with the free tabs and puts them back where they were -- split as
// they were -- before any loose ones. Text, one line per tab:
//
//   hand-layout 1
//   active <i>
//   tab <name-hex> <zoomed> <tree>
//   tree := ( a|s <ratio> <tree> <tree> ) | k:<address-hex>:<id> | -
//
// The first leaf of a tab's tree is its focused pane.

#include "detail.hpp"

#include <charconv>
#include <cstdio>
#include <sstream>

namespace hand {

using namespace hand::detail;

namespace {

std::string hex(std::string_view s) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (const char c : s) {
        out.push_back(kHex[static_cast<unsigned char>(c) >> 4]);
        out.push_back(kHex[static_cast<unsigned char>(c) & 15]);
    }
    return out;
}

std::string unhex(std::string_view s) {
    std::string out;
    const auto nib = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(static_cast<char>(nib(s[i]) << 4 | nib(s[i + 1])));
    return out;
}

const Session* pane_of(const Session& tab, SessionId sid) {
    if (tab.sid == sid) return &tab;
    for (const Session& p : tab.panes)
        if (p.sid == sid) return &p;
    return nullptr;
}

std::string leaf(const Session* se) {
    if (se == nullptr || !se->kept || se->kept_tab == 0) return "-";
    return "k:" + hex(se->kept_address) + ":" + std::to_string(se->kept_tab);
}

void tree(std::string& out, const Session& tab, const PaneTree& t) {
    if (t.leaf()) {
        out += leaf(pane_of(tab, t.sid));
        return;
    }
    char ratio[16];
    std::snprintf(ratio, sizeof ratio, "%.3f", static_cast<double>(t.ratio));
    out += std::string{"( "} + (t.across ? "a " : "s ") + ratio + " ";
    tree(out, tab, t.kids[0]);
    out += ' ';
    tree(out, tab, t.kids[1]);
    out += " )";
}

/// A layout's tree, read back: leaves name keeper tabs.
struct Node {
    bool split = false, across = true;
    float ratio = 0.5f;
    std::string address;
    std::uint64_t id = 0;   // 0: a pane nothing keeps (or gone)
    std::vector<Node> kids;
};

bool parse(std::istringstream& in, Node& n, int depth = 0) {
    std::string tok;
    if (depth > 32 || !(in >> tok)) return false;
    if (tok == "(") {
        std::string dir;
        n.split = true;
        if (!(in >> dir >> n.ratio)) return false;
        n.across = dir == "a";
        n.ratio = std::clamp(n.ratio, 0.05f, 0.95f);
        n.kids.resize(2);
        if (!parse(in, n.kids[0], depth + 1) || !parse(in, n.kids[1], depth + 1)) return false;
        return (in >> tok) && tok == ")";
    }
    if (tok.starts_with("k:")) {
        const auto c = tok.find(':', 2);
        if (c == std::string::npos) return false;
        n.address = unhex(std::string_view{tok}.substr(2, c - 2));
        const std::string_view id = std::string_view{tok}.substr(c + 1);
        (void)std::from_chars(id.data(), id.data() + id.size(), n.id);
    }
    return true;   // "-": a pane that was not kept
}

/// Take the keeper tabs the tree names from `pool`; drop the leaves it
/// doesn't have (a split left with one side is that side). False: nothing left.
bool claim(Node& n, std::vector<msg::KeptTab>& pool, std::vector<msg::KeptTab>& got) {
    if (!n.split) {
        const auto it = std::ranges::find_if(pool, [&](const msg::KeptTab& t) { return n.id != 0 && t.id == n.id && t.address == n.address; });
        if (it == pool.end()) return false;
        got.push_back(*it);
        pool.erase(it);
        return true;
    }
    const bool a = claim(n.kids[0], pool, got), b = claim(n.kids[1], pool, got);
    if (a && b) return true;
    if (!a && !b) return false;
    Node keep = std::move(n.kids[a ? 0 : 1]);
    n = std::move(keep);
    return true;
}

/// The tree with session ids at its leaves, in the order `got` was claimed.
PaneTree to_panes(const Node& n, const std::vector<SessionId>& sids, std::size_t& next) {
    if (!n.split) return PaneTree{.sid = next < sids.size() ? sids[next++] : kNoSession};
    PaneTree t{.across = n.across, .ratio = n.ratio, .shown = n.ratio};
    t.kids.push_back(to_panes(n.kids[0], sids, next));
    t.kids.push_back(to_panes(n.kids[1], sids, next));
    return t;
}

}  // namespace

std::string detail::window_layout(const Model& m) {
    std::string out = "hand-layout 1\nactive " + std::to_string(m.active()) + "\n";
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        const Session& tab = m.at(i);
        if (tab.page()) continue;
        std::string t;
        if (tab.layout.empty()) t = leaf(&tab);
        else tree(t, tab, tab.layout);
        // the focused pane first: a tree is read back with its first leaf in front
        out += "tab " + (tab.name.empty() ? std::string{"-"} : hex(tab.name)) + " " + (tab.zoomed ? "1 " : "0 ") + leaf(&tab) + " " + t + "\n";
    }
    return out;
}

std::size_t detail::restore_layout(Model& m, std::vector<msg::KeptTab>& pool, std::string_view blob, const Launch& first,
                                   bool home_free) {
    std::istringstream in{std::string{blob}};
    std::string line;
    if (!std::getline(in, line) || line != "hand-layout 1") return 0;
    std::size_t active = 0, made = 0;
    bool first_tab = true;
    while (std::getline(in, line)) {
        std::istringstream ln{line};
        std::string kind;
        ln >> kind;
        if (kind == "active") {
            ln >> active;
            continue;
        }
        if (kind != "tab") continue;
        std::string name, zoomed, focus;
        ln >> name >> zoomed >> focus;
        Node root;
        if (!parse(ln, root)) continue;
        std::vector<msg::KeptTab> got;
        if (!claim(root, pool, got)) continue;
        // a Session per pane: the first is the home tab's (when it waits empty)
        std::vector<Session> panes;
        for (std::size_t k = 0; k < got.size(); ++k) {
            if (first_tab && home_free && k == 0) {
                adopt_kept(m, m.at(0), got[0], first);
                continue;
            }
            Session se = App::spawn_session(m, got[k].cwd);
            adopt_kept(m, se, got[k], first);
            panes.push_back(std::move(se));
        }
        const bool into_home = first_tab && home_free;
        std::vector<SessionId> sids;
        if (into_home) sids.push_back(m.at(0).sid);
        for (const Session& p : panes) sids.push_back(p.sid);
        std::size_t next = 0;
        PaneTree t = root.split ? to_panes(root, sids, next) : PaneTree{};
        // the focused pane takes the tab's slot (it was first: written so)
        Session* slot = nullptr;
        if (into_home) {
            slot = &m.at(0);
        } else {
            const std::size_t at = m.tabs.push_back(std::move(panes.front()));
            panes.erase(panes.begin());
            slot = &m.at(at);
        }
        slot->name = name == "-" ? std::string{} : unhex(name);
        slot->layout = std::move(t);
        slot->zoomed = zoomed == "1" && !slot->layout.empty();
        slot->focus_t = 1.0f;
        for (Session& p : panes) {
            p.focus_t = 0.0f;
            slot->panes.push_back(std::move(p));
        }
        // the focused one: the leaf written as `focus`, if it came back
        if (focus.starts_with("k:"))
            for (const msg::KeptTab& g : got)
                if (focus == "k:" + hex(g.address) + ":" + std::to_string(g.id)) {
                    for (const Session& p : slot->panes)
                        if (p.launch && p.launch->adopt == g.id) {
                            const SessionId want = p.sid;
                            if (const auto ti = m.tab_of(slot->sid)) focus_in_tab(m, *ti, want);
                            break;
                        }
                    break;
                }
        first_tab = false;
        ++made;
    }
    if (made > 0 && active < m.tab_count()) activate(m, active);
    return made;
}

}  // namespace hand

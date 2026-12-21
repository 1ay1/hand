// hand::App — panes: a tab split into several shells.
//
// A tab's slot holds its FOCUSED pane's session, so everything that acts on
// "the front tab" (keys, the mouse, search, the view's overlays) acts on the
// focused pane with no change. The slot's session carries the tab's other
// panes and the tree that lays them out; focusing another pane swaps the two
// sessions and moves the tree along.
//
//   split      ⌘D / ctrl+shift+e beside, ⌘⇧D / ctrl+shift+o below: the new
//              pane slides open from the edge, its shell already at its
//              final size (no prompt redrawn at 2 columns mid-slide)
//   focus      a click, or ⌘⌥ arrows / ctrl+alt+arrows (the nearest pane that way)
//   resize     drag a divider, or ⌘⌃ arrows / ctrl+alt+shift+arrows
//   zoom       ⌘⇧↩ / ctrl+shift+enter: the focused pane fills the tab, and back
//   close      ⌘W / ctrl+shift+w, or its shell exits: the neighbour takes the room
//
// And shells move between tabs and places, alive (pty, screen, scrollback):
//   tear-off   drag a tab off the strip onto a pane: it docks on the edge nearest the pointer
//   join       ⌘⇧J / ctrl+shift+j: the last tab you used comes in beside this pane
//   send       ⌘⇧N / alt+shift+N: this pane goes to tab N
//   break      ⌘⇧B / ctrl+shift+b: this pane out to a tab of its own
//   arrange    ⌘⇧A / ctrl+shift+a: a mode where bare keys move, swap, send, bring,
//              rotate, even out, turn and zoom panes (see arrange_key, input_keys.cpp)

#include "detail.hpp"
#include "fx/fx.hpp"

#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <cmath>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

namespace {

bool path_to(const PaneTree& n, SessionId id, std::vector<int>& path) {
    if (n.leaf()) return n.sid == id;
    for (int k = 0; k < 2; ++k) {
        path.push_back(k);
        if (path_to(n.kids[static_cast<std::size_t>(k)], id, path)) return true;
        path.pop_back();
    }
    return false;
}

PaneTree* node_at(PaneTree& root, const std::vector<int>& path) {
    PaneTree* n = &root;
    for (int k : path) {
        if (n->leaf()) return nullptr;
        n = &n->kids[static_cast<std::size_t>(k)];
    }
    return n;
}

SessionId first_leaf(const PaneTree& n) { return n.leaf() ? n.sid : first_leaf(n.kids[0]); }

/// The pane that inherits the room (and the focus) when `id` closes: the
/// nearest pane of its sibling subtree.
SessionId heir_of(const PaneTree& n, SessionId id) {
    if (n.leaf()) return kNoSession;
    for (std::size_t k = 0; k < 2; ++k)
        if (n.kids[k].leaf() && n.kids[k].sid == id) return first_leaf(n.kids[1 - k]);
    for (const auto& kid : n.kids)
        if (const SessionId h = heir_of(kid, id); h != kNoSession) return h;
    return kNoSession;
}

/// Take leaf `id` out: its split is replaced by the sibling.
bool remove_leaf(PaneTree& n, SessionId id) {
    if (n.leaf()) return false;
    for (std::size_t k = 0; k < 2; ++k)
        if (n.kids[k].leaf() && n.kids[k].sid == id) {
            PaneTree keep = std::move(n.kids[1 - k]);
            n = std::move(keep);
            return true;
        }
    for (auto& kid : n.kids)
        if (remove_leaf(kid, id)) return true;
    return false;
}

void lay(const PaneTree& n, Rect r, float dpi, bool shown, std::vector<int>& path, PaneLayout& out) {
    if (n.leaf()) { out.panes.push_back({n.sid, r}); return; }
    const float k = std::clamp(shown ? n.shown : n.ratio, 0.0f, 1.0f);
    const auto snap = [&](float v) { return std::round(v * dpi) / dpi; };
    Rect a = r, b = r;
    float at = 0.0f;
    if (n.across) {
        const float w = snap(r.size.x * k);
        a.size.x = w;
        b.origin.x = r.origin.x + w;
        b.size.x = r.size.x - w;
        at = r.origin.x + w;
    } else {
        const float h = snap(r.size.y * k);
        a.size.y = h;
        b.origin.y = r.origin.y + h;
        b.size.y = r.size.y - h;
        at = r.origin.y + h;
    }
    out.dividers.push_back({path, n.across, at, r});
    path.push_back(0);
    lay(n.kids[0], a, dpi, shown, path, out);
    path.back() = 1;
    lay(n.kids[1], b, dpi, shown, path, out);
    path.pop_back();
}

/// The fewest cells a pane may be squeezed to (by a split, a drag, a key).
constexpr float kMinPaneW = 120.0f, kMinPaneH = 64.0f;

/// The share a split's first child may have, so neither side is smaller than the minimum.
float clamp_ratio(float ratio, float span, bool across) {
    const float least = (across ? kMinPaneW : kMinPaneH) / std::max(span, 1.0f);
    if (least >= 0.5f) return 0.5f;
    return std::clamp(ratio, least, 1.0f - least);
}

/// Things that track the focused pane start over in the pane taking it.
void freshen(Model& m, Session& se) {
    se.grid_key = 0;
    se.cur_known = false;           // the cursor appears where it is: no flight across panes
    se.trail.known = false;
    se.fx.ps.clear();
    se.cur_a = 1.0f;
    se.unread = se.bell = false;
    m.minimap.hover_y = -1.0f;
    m.minimap.open = false;
    m.origin_goal = -1.0f;          // the grid takes its place in the new pane at once, no slide from the old one
}

}  // namespace

// ── geometry ─────────────────────────────────────────────────────────────────

PaneLayout detail::tree_layout(const PaneTree& t, Rect area, float dpi, bool shown) {
    PaneLayout out;
    if (t.empty()) return out;
    std::vector<int> path;
    lay(t, area, std::max(dpi, 0.5f), shown, path, out);
    return out;
}

PaneLayout detail::pane_layout(const Session& tab, Rect area, float dpi, bool shown) {
    if (tab.layout.empty() || tab.panes.empty() || tab.zoomed) {
        PaneLayout out;
        out.panes.push_back({tab.sid, area});
        return out;
    }
    return tree_layout(tab.layout, area, dpi, shown);
}

PaneLayout detail::window_panes(const Model& m) {
    return pane_layout(m.tab(), Rect{0.0f, area_top(m), m.area.x, m.area.y}, m.dpi, true);
}

std::optional<std::size_t> detail::divider_at(const Model& m, Vec2 p) {
    if (!m.split() || m.tab().zoomed) return std::nullopt;
    const PaneLayout l = window_panes(m);
    for (std::size_t i = l.dividers.size(); i-- > 0;) {   // the innermost first: it is the one drawn over
        const Divider& d = l.dividers[i];
        const float along = d.across ? p.y : p.x, across = d.across ? p.x : p.y;
        const float lo = d.across ? d.room.top() : d.room.left(), hi = d.across ? d.room.bottom() : d.room.right();
        if (along >= lo && along < hi && std::fabs(across - d.at) <= kDividerGrab) return i;
    }
    return std::nullopt;
}

std::optional<SessionId> detail::pane_at(const Model& m, Vec2 p) {
    for (const auto& b : window_panes(m).panes)
        if (b.r.contains(p)) return b.sid;
    return std::nullopt;
}

void detail::focus_in_tab(Model& m, std::size_t t, SessionId id) {
    if (t >= m.tab_count()) return;
    Session& slot = m.at(t);
    if (slot.sid == id) return;
    const auto it = std::ranges::find(slot.panes, id, &Session::sid);
    if (it == slot.panes.end()) return;
    const auto k = static_cast<std::size_t>(it - slot.panes.begin());
    // what belongs to the tab, not the pane, stays with the slot
    std::vector<Session> panes = std::move(slot.panes);
    PaneTree layout = std::move(slot.layout);
    const bool zoomed = slot.zoomed;
    std::string name = std::move(slot.name);
    Session next = std::move(panes[k]);
    panes[k] = std::move(slot);
    panes[k].panes.clear();
    panes[k].layout = {};
    panes[k].zoomed = false;
    panes[k].name.clear();
    slot = std::move(next);
    slot.panes = std::move(panes);
    slot.layout = std::move(layout);
    slot.zoomed = zoomed;
    slot.name = std::move(name);
    if (t == m.active()) {
        freshen(m, slot);
        wake_blink(m);
    }
}

namespace {
bool tree_settled(const PaneTree& n) {
    if (n.leaf()) return true;
    return n.shown == n.ratio && tree_settled(n.kids[0]) && tree_settled(n.kids[1]);
}
void ease_tree(PaneTree& n, float k) {
    if (n.leaf()) return;
    n.shown += (n.ratio - n.shown) * k;
    if (std::fabs(n.ratio - n.shown) < 0.001f) n.shown = n.ratio;
    for (auto& kid : n.kids) ease_tree(kid, k);
}
}  // namespace

bool detail::panes_settled(const Model& m) {
    const Session& t = m.tab();
    if (t.focus_t != 1.0f) return false;
    for (const Session& p : t.panes) if (p.focus_t != 0.0f) return false;
    return t.layout.empty() || tree_settled(t.layout);
}

void detail::ease_panes(Model& m, double dt) {
    Session& t = m.tab();
    const float k = 1.0f - std::exp(-static_cast<float>(dt) * 15.0f * std::max(m.cfg.motion_speed, 0.1f));
    if (!t.layout.empty()) ease_tree(t.layout, m.cfg.motion ? k : 1.0f);
    const auto ease = [&](float& v, float goal) {
        v += (goal - v) * (m.cfg.motion ? std::min(1.0f, k * 1.4f) : 1.0f);
        if (std::fabs(goal - v) < 0.01f) v = goal;
    };
    ease(t.focus_t, 1.0f);
    for (Session& p : t.panes) ease(p.focus_t, 0.0f);
}

// ── messages ─────────────────────────────────────────────────────────────────

App::Cmd App::update(Model& m, SplitPane s) {
    Session& tab = m.tab();
    if (tab.page() || !tab.term) return {};
    // another shell where you are -- on that machine too, for an ssh pane
    return split_with(m, spawn_like(m, tab), s.across);
}

App::Cmd detail::split_with(Model& m, Session ns, bool across) {
    Session& tab = m.tab();
    if (tab.page() || !tab.term) return {};
    // room for two: each side at least the smallest pane
    const float room = across ? m.size.x : m.size.y;
    if (room < 2.0f * (across ? kMinPaneW : kMinPaneH)) {
        m.toast.card = Toast{.title = "no room to split", .body = "this pane is too small for two", .kind = Toast::Kind::info};
        ++m.toast.serial;
        return {};
    }
    if (tab.zoomed) tab.zoomed = false;
    const SessionId old = tab.sid, fresh = ns.sid;
    // the focused leaf becomes a split: the old pane first, the new one after it
    PaneTree leaf{.sid = old};
    PaneTree split{.across = across, .ratio = 0.5f, .shown = m.cfg.motion ? 1.0f : 0.5f};
    split.kids.push_back(std::move(leaf));
    split.kids.push_back(PaneTree{.sid = fresh});
    if (tab.layout.empty()) {
        tab.layout = std::move(split);
    } else {
        std::vector<int> path;
        if (!path_to(tab.layout, old, path)) return {};
        if (PaneTree* n = node_at(tab.layout, path)) *n = std::move(split);
    }
    ns.focus_t = 0.0f;
    tab.panes.push_back(std::move(ns));
    focus_in_tab(m, m.active(), fresh);
    App::fit(m);   // every pane at its final size: the new shell starts there
    if (!m.arrange.open) teach(m, Tip::split);
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, ClosePane c) {
    const auto t = m.tab_of(c.sid);
    if (!t) return {};
    if (m.at(*t).panes.empty()) return update(m, CloseTab{TabIndex{*t}, c.confirm, c.ended});   // the last pane: the tab goes
    const Session* se = m.session(c.sid);
    if (c.confirm == Confirm::asking && m.cfg.close_confirm != CloseConfirm::never && !m.dialog.ask) {
        if (!busy_of(m, *se, nullptr).empty() || m.cfg.close_confirm == CloseConfirm::always) {
            m.dialog.ask = Ask{.kind = Ask::Kind::close_tab, .sid = c.sid, .pane = true, .focus = 1};
            return {};
        }
    }
    Session& slot = m.at(*t);
    if (slot.sid == c.sid)   // the focused pane: its neighbour takes the focus first
        focus_in_tab(m, *t, heir_of(slot.layout, c.sid));
    Session& tab = m.at(*t);
    (void)remove_leaf(tab.layout, c.sid);
    // its program ends with it (a kept tab's too: closing is not detaching),
    // torn down on the world lane as a closing tab's is
    Cmd teardown;
    for (const Session& p : tab.panes)
        if (p.sid == c.sid && p.pty) teardown = Cmd::run(fx::pty_release, p.pty.share());
    std::erase_if(tab.panes, [&](const Session& p) { return p.sid == c.sid; });
    if (tab.panes.empty()) { tab.layout = {}; tab.zoomed = false; }
    if (m.dialog.ask && m.dialog.ask->sid == c.sid) m.dialog.ask.reset();
    if (*t == m.active()) m.origin_goal = -1.0f;
    fit(m);
    return Cmd::batch(std::move(teardown), *t == m.active() ? Cmd{SetTitle{m.tab().title}} : Cmd{});
}

App::Cmd App::update(Model& m, FocusPane f) {
    if (m.tab().sid == f.sid || !m.split()) return {};
    focus_in_tab(m, m.active(), f.sid);
    fit(m);
    return SetTitle{m.tab().title};
}

std::optional<SessionId> detail::neighbour(const Model& m, Dir dir) {
    if (!m.split() || m.tab().zoomed) return std::nullopt;
    const PaneLayout l = pane_layout(m.tab(), Rect{0.0f, 0.0f, m.area.x, m.area.y}, m.dpi, false);
    const auto me = std::ranges::find(l.panes, m.tab().sid, &PaneBox::sid);
    if (me == l.panes.end()) return std::nullopt;
    const Rect a = me->r;
    // the panes past this one's edge that way, the one sharing the most of
    // that edge (ties: the nearest to the cursor's row / column)
    const auto cur = m.tab().term->cursor();
    const float cx = a.left() + m.metrics.origin_x + (static_cast<float>(cur.col) + 0.5f) * m.metrics.cell_w;
    const float cy = a.top() + m.metrics.origin_y + (static_cast<float>(cur.row) + 0.5f) * m.metrics.cell_h;
    const PaneBox* best = nullptr;
    float best_overlap = 0.0f, best_dist = 1e9f;
    for (const auto& b : l.panes) {
        if (b.sid == m.tab().sid) continue;
        const Rect r = b.r;
        bool beyond = false;
        float overlap = 0.0f, dist = 0.0f;
        switch (dir) {
            case Dir::left:  beyond = r.right() <= a.left() + 0.5f;  overlap = std::min(r.bottom(), a.bottom()) - std::max(r.top(), a.top()); dist = std::fabs(r.center().y - cy); break;
            case Dir::right: beyond = r.left() >= a.right() - 0.5f;  overlap = std::min(r.bottom(), a.bottom()) - std::max(r.top(), a.top()); dist = std::fabs(r.center().y - cy); break;
            case Dir::up:    beyond = r.bottom() <= a.top() + 0.5f;  overlap = std::min(r.right(), a.right()) - std::max(r.left(), a.left()); dist = std::fabs(r.center().x - cx); break;
            case Dir::down:  beyond = r.top() >= a.bottom() - 0.5f;  overlap = std::min(r.right(), a.right()) - std::max(r.left(), a.left()); dist = std::fabs(r.center().x - cx); break;
        }
        // only the panes that touch this one's edge
        const bool touching = dir == Dir::left ? std::fabs(r.right() - a.left()) < 1.0f
                            : dir == Dir::right ? std::fabs(r.left() - a.right()) < 1.0f
                            : dir == Dir::up ? std::fabs(r.bottom() - a.top()) < 1.0f
                                             : std::fabs(r.top() - a.bottom()) < 1.0f;
        if (!beyond || !touching || overlap <= 0.0f) continue;
        // the pane under the cursor's row (column) wins; else the one sharing the most
        const bool under = dir == Dir::left || dir == Dir::right ? (cy >= r.top() && cy < r.bottom()) : (cx >= r.left() && cx < r.right());
        const float score = under ? 1e6f : overlap;
        if (!best || score > best_overlap || (score == best_overlap && dist < best_dist)) { best = &b; best_overlap = score; best_dist = dist; }
    }
    if (!best) return std::nullopt;
    return best->sid;
}

App::Cmd App::update(Model& m, FocusDir f) {
    const auto to = neighbour(m, f.dir);
    if (!to) return {};
    return update(m, FocusPane{*to});
}

App::Cmd App::update(Model& m, ResizePane r) {
    Session& tab = m.tab();
    if (!m.split() || tab.zoomed) return {};
    const bool across = r.dir == Dir::left || r.dir == Dir::right;
    std::vector<int> path;
    if (!path_to(tab.layout, tab.sid, path)) return {};
    // the nearest split on that axis above the focused pane: its divider moves
    const PaneLayout l = pane_layout(tab, Rect{0.0f, 0.0f, m.area.x, m.area.y}, m.dpi, false);
    for (std::size_t depth = path.size(); depth-- > 0;) {
        std::vector<int> at(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(depth));
        PaneTree* n = node_at(tab.layout, at);
        if (!n || n->leaf() || n->across != across) continue;
        const auto d = std::ranges::find(l.dividers, at, &Divider::path);
        const float span = d != l.dividers.end() ? (across ? d->room.size.x : d->room.size.y) : (across ? m.area.x : m.area.y);
        const float step = std::max(m.metrics.cell_w * (across ? 4.0f : 0.0f) + m.metrics.cell_h * (across ? 0.0f : 2.0f), 8.0f) / std::max(span, 1.0f);
        const float sign = r.dir == Dir::right || r.dir == Dir::down ? 1.0f : -1.0f;
        n->ratio = n->shown = clamp_ratio(n->ratio + sign * step, span, across);
        fit(m);
        return {};
    }
    return {};
}

App::Cmd App::update(Model& m, ZoomPane) {
    if (!m.split()) return {};
    m.tab().zoomed = !m.tab().zoomed;
    m.origin_goal = -1.0f;
    fit(m);
    return {};
}

App::Cmd App::update(Model& m, DividerPress p) {
    const PaneLayout l = window_panes(m);
    if (p.divider >= l.dividers.size()) return {};
    const Divider& d = l.dividers[p.divider];
    const PaneTree* n = node_at(m.tab().layout, d.path);
    if (!n || n->leaf()) return {};
    m.pane_drag = Model::PaneDrag{.path = d.path, .ratio0 = n->ratio, .span = d.across ? d.room.size.x : d.room.size.y, .across = d.across};
    return {};
}

App::Cmd App::update(Model& m, DividerDrag d) {
    if (!m.pane_drag) return {};
    PaneTree* n = node_at(m.tab().layout, m.pane_drag->path);
    if (!n || n->leaf()) { m.pane_drag.reset(); return {}; }
    const float travel = m.pane_drag->across ? d.travel.x() : d.travel.y();
    const float want = clamp_ratio(m.pane_drag->ratio0 + travel / std::max(m.pane_drag->span, 1.0f), m.pane_drag->span, m.pane_drag->across);
    if (want == n->ratio) return {};
    n->ratio = n->shown = want;   // it follows the pointer exactly: no glide
    fit(m);
    return {};
}

App::Cmd App::update(Model& m, DividerRelease) {
    m.pane_drag.reset();
    return {};
}

// ── moving shells between tabs and places ───────────────────────────────────────
//
// Two moves do everything: LIFT shells out of where they are (a whole tab,
// or one pane of a split), and GRAFT them beside a pane, on one of its sides.
// Join, move, send, bring and break are each a lift and a graft (or a new
// tab). The sessions travel whole -- pty, screen, scrollback, reader stream
// (keyed by sid) -- so the shells never notice, beyond a SIGWINCH.

namespace {

/// Shells on their way elsewhere in the window: the sessions, the tree that
/// lays them out, and which of them had the focus.
struct Lifted {
    std::vector<Session> sessions;
    PaneTree             tree;
    SessionId            focus = kNoSession;
};

/// Tab t, whole, out of the strip (never the last tab).
Lifted lift_tab(Model& m, std::size_t t) {
    Session& slot = m.at(t);
    Lifted l;
    l.focus = slot.sid;
    l.tree = slot.layout.empty() ? PaneTree{.sid = slot.sid} : std::move(slot.layout);
    for (Session& p : slot.panes) l.sessions.push_back(std::move(p));
    slot.panes.clear();
    slot.layout = {};
    slot.zoomed = false;
    slot.name.clear();
    l.sessions.push_back(std::move(slot));
    m.tabs.erase(t);
    return l;
}

/// Pane `sid` out of tab t, a split one (the tab keeps its other panes).
Lifted lift_pane(Model& m, std::size_t t, SessionId sid) {
    if (m.at(t).sid == sid) focus_in_tab(m, t, heir_of(m.at(t).layout, sid));   // its neighbour takes the focus first
    Session& slot = m.at(t);
    (void)remove_leaf(slot.layout, sid);
    Lifted l{.tree = PaneTree{.sid = sid}, .focus = sid};
    const auto it = std::ranges::find(slot.panes, sid, &Session::sid);
    l.sessions.push_back(std::move(*it));
    slot.panes.erase(it);
    if (slot.panes.empty()) { slot.layout = {}; slot.zoomed = false; }
    return l;
}

/// Lifted shells in beside pane `into`, on its `side`; that tab comes to the
/// front with the focus where it was among them. The new room slides open
/// from that side.
void graft(Model& m, SessionId into, Dir side, Lifted l) {
    const auto t = m.tab_of(into);
    if (!t) return;
    Session& slot = m.at(*t);
    if (slot.layout.empty()) slot.layout = PaneTree{.sid = slot.sid};
    std::vector<int> path;
    if (!path_to(slot.layout, into, path)) return;
    PaneTree* n = node_at(slot.layout, path);
    const bool first = dir_first(side);
    PaneTree split{.across = dir_across(side), .ratio = 0.5f, .shown = m.cfg.motion ? (first ? 0.0f : 1.0f) : 0.5f};
    PaneTree here = std::move(*n);
    if (first) { split.kids.push_back(std::move(l.tree)); split.kids.push_back(std::move(here)); }
    else { split.kids.push_back(std::move(here)); split.kids.push_back(std::move(l.tree)); }
    *n = std::move(split);
    slot.zoomed = false;
    for (Session& s : l.sessions) {
        s.panes.clear();
        s.layout = {};
        s.zoomed = false;
        s.name.clear();
        s.focus_t = 0.0f;   // it fades up as it takes the focus
        s.grid_key = 0;
        slot.panes.push_back(std::move(s));
    }
    activate(m, *t);
    focus_in_tab(m, *t, l.focus);
    freshen(m, m.tab());
    wake_blink(m);
    App::fit(m);
}

/// A close question about a shell that is moving names a tab that may be
/// gone or another one now: it is dropped (asking again costs a key).
void forget_close_question(Model& m) {
    if (m.dialog.ask && m.dialog.ask->kind == Ask::Kind::close_tab) m.dialog.ask.reset();
}

App::Cmd no_room(Model& m) {
    m.toast.card = Toast{.title = "no room there", .body = "that pane is too small to share", .kind = Toast::Kind::info};
    ++m.toast.serial;
    return {};
}

/// Panes along `across` under n (a split the other way counts as one).
float weight(const PaneTree& n, bool across) {
    if (n.leaf() || n.across != across) return 1.0f;
    return weight(n.kids[0], across) + weight(n.kids[1], across);
}
void equalize(PaneTree& n) {
    if (n.leaf()) return;
    const float a = weight(n.kids[0], n.across), b = weight(n.kids[1], n.across);
    n.ratio = a / (a + b);   // `shown` eases after it: the panes glide to their shares
    for (auto& k : n.kids) equalize(k);
}

void leaves(PaneTree& n, std::vector<PaneTree*>& out) {
    if (n.leaf()) { out.push_back(&n); return; }
    for (auto& k : n.kids) leaves(k, out);
}

/// Every pane of the front tab at least the smallest pane.
bool roomy(const Model& m) {
    const Session& tab = m.tab();
    if (tab.layout.empty()) return true;
    for (const auto& b : tree_layout(tab.layout, Rect{0.0f, 0.0f, m.area.x, m.area.y}, m.dpi, false).panes)
        if (b.r.size.x < kMinPaneW - 1.0f || b.r.size.y < kMinPaneH - 1.0f) return false;
    return true;
}

}  // namespace

Rect detail::room_of(const Model& m, SessionId sid) {
    const Rect whole{0.0f, 0.0f, m.area.x, m.area.y};
    const auto t = m.tab_of(sid);
    if (!t || m.at(*t).layout.empty()) return whole;
    for (const auto& b : tree_layout(m.at(*t).layout, whole, m.dpi, false).panes)
        if (b.sid == sid) return b.r;
    return whole;
}

bool detail::fits_split(const Model& m, SessionId sid, bool across) {
    const Rect r = room_of(m, sid);
    return across ? r.size.x >= 2.0f * kMinPaneW : r.size.y >= 2.0f * kMinPaneH;
}

Dir detail::auto_side(const Model& m, SessionId into) {
    // the longer side, by eye: a cell is about twice as tall as wide, so a
    // pane reads "wide" well before its pixels are square
    const Rect r = room_of(m, into);
    if (r.size.x >= r.size.y * 1.4f) return fits_split(m, into, true) || !fits_split(m, into, false) ? Dir::right : Dir::down;
    return fits_split(m, into, false) || !fits_split(m, into, true) ? Dir::down : Dir::right;
}

Rect detail::half_of(Rect r, Dir side) {
    if (dir_across(side)) {
        r.size.x *= 0.5f;
        if (side == Dir::right) r.origin.x += r.size.x;
    } else {
        r.size.y *= 0.5f;
        if (side == Dir::down) r.origin.y += r.size.y;
    }
    return r;
}

std::optional<Dock> detail::dock_at(const Model& m, Vec2 p) {
    if (m.tab().page() || !m.tab().term) return std::nullopt;
    for (const auto& b : window_panes(m).panes) {
        if (!b.r.contains(p)) continue;
        // the nearest edge, in the pane's own proportions: its diagonals
        // cut it into four, so every point picks a side and none is dead
        const float u = (p.x - b.r.left()) / std::max(b.r.size.x, 1.0f), v = (p.y - b.r.top()) / std::max(b.r.size.y, 1.0f);
        Dir side = Dir::left;
        float best = u;
        if (1.0f - u < best) { best = 1.0f - u; side = Dir::right; }
        if (v < best) { best = v; side = Dir::up; }
        if (1.0f - v < best) side = Dir::down;
        return Dock{.into = b.sid, .side = side, .room = fits_split(m, b.sid, dir_across(side))};
    }
    return std::nullopt;
}

std::optional<Rect> detail::dock_goal(const Model& m) {
    const Dock* dp = m.strip.tear && m.strip.tear->dock               ? &*m.strip.tear->dock
                   : m.arrange.hold && m.arrange.hold->dock ? &*m.arrange.hold->dock : nullptr;
    if (!dp) return std::nullopt;
    const Dock& d = *dp;
    for (const auto& b : pane_layout(m.tab(), Rect{0.0f, 0.0f, m.area.x, m.area.y}, m.dpi, true).panes)
        if (b.sid == d.into) return d.swap ? b.r : half_of(b.r, d.side);
    return std::nullopt;
}

App::Cmd App::update(Model& m, JoinTab j) {
    const auto from = m.tab_of(j.tab), to = m.tab_of(j.into);
    if (!from || !to || *from == *to || m.at(*from).page() || m.at(*to).page()) return {};
    if (!fits_split(m, j.into, dir_across(j.side))) return no_room(m);
    forget_close_question(m);
    Lifted l = lift_tab(m, *from);
    m.strip.switch_t = 1.0f;   // the same window, rearranged: no tab slide over the pane's own
    graft(m, j.into, j.side, std::move(l));
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, MovePane p) {
    const auto from = m.tab_of(p.sid), to = m.tab_of(p.into);
    if (!from || !to || p.sid == p.into || m.at(*from).page() || m.at(*to).page()) return {};
    if (m.at(*from).panes.empty()) return update(m, JoinTab{p.sid, p.into, p.side});   // a tab of one pane: the tab goes
    if (!fits_split(m, p.into, dir_across(p.side))) return no_room(m);
    forget_close_question(m);
    Lifted l = lift_pane(m, *from, p.sid);
    if (*from != *to) m.strip.switch_t = 1.0f;
    graft(m, p.into, p.side, std::move(l));
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, SendPane s) {
    const auto from = m.tab_of(s.sid);
    if (!from || m.at(*from).page()) return {};
    const std::size_t to = s.to.get();
    if (to >= m.tab_count()) return update(m, BreakPane{s.sid});   // past the last: a tab of its own
    if (to == *from || m.at(to).page()) return {};
    const SessionId into = m.at(to).sid;   // beside that tab's focused pane
    return update(m, MovePane{s.sid, into, auto_side(m, into)});
}

App::Cmd App::update(Model& m, BringTab b) {
    const std::size_t from = b.from.get();
    if (from >= m.tab_count() || from == m.active() || m.tab().page()) return {};
    const SessionId into = m.tab().sid;
    return update(m, JoinTab{m.at(from).sid, into, auto_side(m, into)});
}

App::Cmd App::update(Model& m, BreakPane b) {
    const auto t = m.tab_of(b.sid);
    if (!t || m.at(*t).panes.empty()) return {};   // already a tab of its own
    forget_close_question(m);
    Lifted l = lift_pane(m, *t, b.sid);
    Session se = std::move(l.sessions.front());
    se.focus_t = 1.0f;
    se.grid_key = 0;
    const std::size_t at = m.tabs.insert(*t + 1, std::move(se));   // right beside the tab it left
    m.strip.switch_dir = 1;
    activate(m, at);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    freshen(m, m.tab());
    fit(m);
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, SwapPane s) {
    const auto other = neighbour(m, s.dir);
    if (!other) return {};
    Session& tab = m.tab();
    std::vector<int> a, b;
    if (!path_to(tab.layout, tab.sid, a) || !path_to(tab.layout, *other, b)) return {};
    node_at(tab.layout, a)->sid = *other;   // the focus goes with the shell: you carry it over
    node_at(tab.layout, b)->sid = tab.sid;
    m.origin_goal = -1.0f;
    fit(m);
    return {};
}

App::Cmd App::update(Model& m, RotatePanes r) {
    if (!m.split() || m.tab().zoomed) return {};
    std::vector<PaneTree*> ls;
    leaves(m.tab().layout, ls);
    std::vector<SessionId> ids;
    for (const PaneTree* l : ls) ids.push_back(l->sid);
    if (r.step == Step::forward) std::ranges::rotate(ids, ids.end() - 1);   // each to the next place
    else std::ranges::rotate(ids, ids.begin() + 1);
    for (std::size_t i = 0; i < ls.size(); ++i) ls[i]->sid = ids[i];
    m.origin_goal = -1.0f;
    fit(m);
    return {};
}

App::Cmd App::update(Model& m, EqualizePanes) {
    if (!m.split()) return {};
    equalize(m.tab().layout);
    if (!m.cfg.motion) ease_panes(m, 1.0);
    fit(m);
    return {};
}

App::Cmd App::update(Model& m, FlipSplit) {
    if (!m.split() || m.tab().zoomed) return {};
    Session& tab = m.tab();
    std::vector<int> path;
    if (!path_to(tab.layout, tab.sid, path) || path.empty()) return {};
    path.pop_back();   // the split holding the focused pane
    PaneTree* n = node_at(tab.layout, path);
    if (!n || n->leaf()) return {};
    n->across = !n->across;
    n->shown = n->ratio;   // a turn has no slide that reads: it lands
    if (!roomy(m)) {
        n->across = !n->across;
        return no_room(m);
    }
    m.origin_goal = -1.0f;
    fit(m);
    return {};
}

// ── a pane in the mouse's hand ──

App::Cmd App::update(Model& m, PaneGrab g) {
    const auto t = m.tab_of(g.sid);
    if (!t || *t != m.active() || m.tab().page()) return {};
    Cmd c;
    if (g.sid != m.tab().sid) c = update(m, FocusPane{g.sid});   // pressed: it lights up at once
    m.menu.open = false;
    m.arrange.hold = PaneHold{.sid = g.sid, .from = g.at, .at = g.at};
    return c;
}

App::Cmd App::update(Model& m, PaneGrabAt g) {
    if (!m.arrange.hold) return {};
    PaneHold& h = *m.arrange.hold;
    h.at = g.at;
    const Vec2 d = g.at - h.from;
    if (!h.moving && d.x * d.x + d.y * d.y < 36.0f) return {};   // a click wobbles; a drag travels
    h.moving = true;
    const std::optional<Dock> was = h.dock;
    h.to_strip = m.tab_count() > 1 && m.split() && in_strip(m, g.at);
    h.dock = h.to_strip ? std::nullopt : dock_at(m, g.at);
    if (h.dock && h.dock->into == h.sid) h.dock.reset();   // over itself: put back
    if (h.dock) {
        // the middle of a pane: trade places with it (the sides: beside it)
        for (const auto& b : window_panes(m).panes) {
            if (b.sid != h.dock->into) continue;
            const float u = (g.at.x - b.r.left()) / std::max(b.r.size.x, 1.0f), v = (g.at.y - b.r.top()) / std::max(b.r.size.y, 1.0f);
            if (std::fabs(u - 0.5f) < 0.2f && std::fabs(v - 0.5f) < 0.2f) {
                h.dock->swap = true;
                h.dock->room = true;
            }
        }
    }
    if (h.dock && (!was || was->into != h.dock->into)) {   // a new pane: the preview starts as all of it
        for (const auto& b : pane_layout(m.tab(), Rect{0.0f, 0.0f, m.area.x, m.area.y}, m.dpi, true).panes)
            if (b.sid == h.dock->into) m.strip.dock_shown = b.r;
    }
    if (!m.cfg.motion) {
        if (const auto goal = dock_goal(m)) m.strip.dock_shown = *goal;
        m.strip.dock_t = h.dock ? 1.0f : 0.0f;
    }
    return {};
}

App::Cmd App::update(Model& m, PaneDrop) {
    const std::optional<PaneHold> h = std::exchange(m.arrange.hold, std::nullopt);
    m.strip.dock_t = 0.0f;
    if (!h || !h->moving || !m.tab_of(h->sid)) return {};   // a click: the press focused it
    if (h->to_strip) return update(m, BreakPane{h->sid});
    if (!h->dock) return {};
    if (h->dock->swap) {
        Session& tab = m.tab();
        std::vector<int> a, b;
        if (!path_to(tab.layout, h->sid, a) || !path_to(tab.layout, h->dock->into, b)) return {};
        node_at(tab.layout, a)->sid = h->dock->into;
        node_at(tab.layout, b)->sid = h->sid;
        m.origin_goal = -1.0f;
        fit(m);
        return {};
    }
    if (!h->dock->room) return no_room(m);
    return update(m, MovePane{h->sid, h->dock->into, h->dock->side});
}

}  // namespace hand


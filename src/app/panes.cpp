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

#include "detail.hpp"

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
    // room for two: each side at least the smallest pane
    const float room = s.across ? m.size.x : m.size.y;
    if (room < 2.0f * (s.across ? kMinPaneW : kMinPaneH)) {
        m.toast.card = Toast{.title = "no room to split", .body = "this pane is too small for two", .kind = Toast::Kind::info};
        ++m.toast.serial;
        return {};
    }
    if (tab.zoomed) tab.zoomed = false;
    const std::string cwd = tab.term->cwd();   // the new pane opens where you are
    Session ns = spawn_session(m, cwd);
    const SessionId old = tab.sid, fresh = ns.sid;
    // the focused leaf becomes a split: the old pane first, the new one after it
    PaneTree leaf{.sid = old};
    PaneTree split{.across = s.across, .ratio = 0.5f, .shown = m.cfg.motion ? 1.0f : 0.5f};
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
    fit(m);   // every pane at its final size: the new shell starts there
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, ClosePane c) {
    const auto t = m.tab_of(c.sid);
    if (!t) return {};
    if (m.at(*t).panes.empty()) return update(m, CloseTab{TabIndex{*t}, c.confirm});   // the last pane: the tab goes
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
    std::erase_if(tab.panes, [&](const Session& p) { return p.sid == c.sid; });   // its pty dies with it
    if (tab.panes.empty()) { tab.layout = {}; tab.zoomed = false; }
    if (m.dialog.ask && m.dialog.ask->sid == c.sid) m.dialog.ask.reset();
    if (*t == m.active()) m.origin_goal = -1.0f;
    fit(m);
    return *t == m.active() ? Cmd{SetTitle{m.tab().title}} : Cmd{};
}

App::Cmd App::update(Model& m, FocusPane f) {
    if (m.tab().sid == f.sid || !m.split()) return {};
    focus_in_tab(m, m.active(), f.sid);
    fit(m);
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, FocusDir f) {
    if (!m.split() || m.tab().zoomed) return {};
    const PaneLayout l = pane_layout(m.tab(), Rect{0.0f, 0.0f, m.area.x, m.area.y}, m.dpi, false);
    const auto me = std::ranges::find(l.panes, m.tab().sid, &PaneBox::sid);
    if (me == l.panes.end()) return {};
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
        switch (f.dir) {
            case Dir::left:  beyond = r.right() <= a.left() + 0.5f;  overlap = std::min(r.bottom(), a.bottom()) - std::max(r.top(), a.top()); dist = std::fabs(r.center().y - cy); break;
            case Dir::right: beyond = r.left() >= a.right() - 0.5f;  overlap = std::min(r.bottom(), a.bottom()) - std::max(r.top(), a.top()); dist = std::fabs(r.center().y - cy); break;
            case Dir::up:    beyond = r.bottom() <= a.top() + 0.5f;  overlap = std::min(r.right(), a.right()) - std::max(r.left(), a.left()); dist = std::fabs(r.center().x - cx); break;
            case Dir::down:  beyond = r.top() >= a.bottom() - 0.5f;  overlap = std::min(r.right(), a.right()) - std::max(r.left(), a.left()); dist = std::fabs(r.center().x - cx); break;
        }
        // only the panes that touch this one's edge
        const bool touching = f.dir == Dir::left ? std::fabs(r.right() - a.left()) < 1.0f
                            : f.dir == Dir::right ? std::fabs(r.left() - a.right()) < 1.0f
                            : f.dir == Dir::up ? std::fabs(r.bottom() - a.top()) < 1.0f
                                               : std::fabs(r.top() - a.bottom()) < 1.0f;
        if (!beyond || !touching || overlap <= 0.0f) continue;
        // the pane under the cursor's row (column) wins; else the one sharing the most
        const bool under = f.dir == Dir::left || f.dir == Dir::right ? (cy >= r.top() && cy < r.bottom()) : (cx >= r.left() && cx < r.right());
        const float score = under ? 1e6f : overlap;
        if (!best || score > best_overlap || (score == best_overlap && dist < best_dist)) { best = &b; best_overlap = score; best_dist = dist; }
    }
    if (!best) return {};
    return update(m, FocusPane{best->sid});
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

}  // namespace hand

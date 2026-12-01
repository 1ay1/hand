// hand::App — tabs: open, close, switch, reorder.

#include "detail.hpp"
#include "fx/fx.hpp"

#include <hand/core/shell.hpp>

#include <mayag/widget/ssh.hpp>
#include <mayag/widget/term_dialog.hpp>
#include <mayag/widget/toast.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hand {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

App::Cmd App::update(Model& m, NewTab) {
    const std::string cwd = m.tab().term ? m.tab().term->cwd() : std::string{};   // the new tab opens where you are
    return new_tab_in(m, cwd);
}

App::Cmd App::new_tab_in(Model& m, const std::string& cwd) {
    const bool first_split = m.tab_count() == 1 && !m.cfg.strip_always();
    const std::size_t i = m.tabs.push_back(spawn_session(m, cwd));
    m.strip.switch_dir = 1;
    activate(m, i);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    if (first_split && !m.cfg.motion) m.strip.t = 1.0f;
    fit(m);
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, CloseTab c) {
    const std::size_t i = c.tab.get();
    if (i >= m.tab_count()) return {};
    // unsaved edits are always asked about -- "close.confirm never" is about
    // running programs, and a lost edit can't be got back
    if (c.confirm == Confirm::asking && !m.dialog.ask && m.at(i).file && !m.at(i).file->loading && m.at(i).file->st.ed.dirty()) {
        m.dialog.ask = Ask{.kind = Ask::Kind::close_file, .sid = m.at(i).sid, .focus = 2};
        return {};
    }
    if (c.confirm == Confirm::asking && m.cfg.close_confirm != CloseConfirm::never && !m.dialog.ask) {
        const bool busy = !busy_of(m, m.at(i), nullptr).empty();
        if (busy || m.cfg.close_confirm == CloseConfirm::always) {
            m.dialog.ask = Ask{.kind = m.tab_count() == 1 ? Ask::Kind::quit : Ask::Kind::close_tab, .sid = m.at(i).sid, .focus = 1};
            return {};
        }
    }
    if (m.tab_count() == 1) {   // the last one: like foot, the window goes with it
        if (!m.cfg.demo) return Cmd::batch(Cmd::run(fx::save_config, m.cfg, m.env.config_path), Cmd::quit());
        return Cmd::quit();
    }
    if (i == m.active()) {
        const std::size_t to = i + 1 < m.tab_count() ? i + 1 : i - 1;   // the neighbour on the right, else left
        m.strip.switch_dir = to > i ? 1 : -1;
        activate(m, to);
        m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    }
    // the closing session's pty dies with its Session (SIGHUP to the shell)
    const bool closing_settings = m.at(i).settings;
    const bool closing_hosts = m.at(i).hosts;
    // A remote file closed clean: its text as last saved is what reopening
    // it shows (one stat then confirms it). Edited and discarded: forgotten,
    // so a reopen never shows a version the host does not have.
    if (const FileDoc* d = m.at(i).file ? &*m.at(i).file : nullptr; d && d->host && !d->loading && d->error.empty()) {
        const auto key = RemoteFileCache::key(*d->host, d->path);
        if (!d->st.ed.dirty() && !d->saving)
            m.remote_files.put(key, d->disk_mtime, std::make_shared<const std::string>(text_editor_ops::file_text(d->st)));
        else m.remote_files.forget(key);
    }
    const SessionId gone = m.at(i).sid;
    m.tabs.erase(i);   // the active tab stays in front
    // a question about that tab has nothing left to ask (closing a shown
    // "close tab 3?" by any other way: exit, a dropped link, the mouse)
    if (m.dialog.ask && m.dialog.ask->sid == gone) m.dialog.ask.reset();
    if (m.tab_count() == 1 && !m.cfg.strip_always() && !m.cfg.motion) m.strip.t = 0.0f;
    fit(m);
    if (closing_hosts) {   // a draft not saved goes with the tab (saving is ⏎ / ⌘S)
        m.ssh.manager.open = m.tab().hosts;
        m.ssh.manager.t = m.ssh.manager.open ? 1.0f : 0.0f;
        m.ssh.manager.ui.editing = m.ssh.manager.ui.confirm_delete = m.ssh.manager.ui.import_open = false;
    }
    if (closing_settings) {   // done with them: what was changed is kept
        m.settings.open = m.tab().settings;
        if (!m.cfg.demo) return Cmd::batch(SetTitle{m.tab().title}, Cmd::run(fx::save_config, m.cfg, m.env.config_path));
    }
    return SetTitle{m.tab().title};
}

App::Cmd App::update(Model& m, SelectTab st) {
    const std::size_t i = st.tab.get();
    if (i >= m.tab_count() || i == m.active()) return {};
    m.strip.switch_dir = i > m.active() ? 1 : -1;
    activate(m, i);
    m.strip.switch_t = m.cfg.motion ? 0.0f : 1.0f;
    std::vector<Cmd> cmds;
    cmds.push_back(SetTitle{m.tab().title});
    cmds.push_back(pane_sync(m));
    // back on an editor: the shell may have committed meanwhile -- what HEAD has, again
    if (const auto& f = m.tab().file; f && !f->loading && f->error.empty() && !m.cfg.demo)
        cmds.push_back(f->host ? Cmd::task(fx::base_remote_file, m.tab().sid, *f->host, m.ssh.book, f->path)
                               : Cmd::task(fx::base_file, m.tab().sid, f->path));
    return Cmd::batch(std::move(cmds));
}

/// ctrl+`: the editor and the terminal it came from, one key apart. From a
/// file: its shell (or, if that tab is gone, the nearest terminal); from a
/// terminal: the file it opened last, if still open.
App::Cmd App::update(Model& m, ToggleShell) {
    const Session& se = m.tab();
    std::optional<std::size_t> to;
    if (se.file) {
        to = m.tabs.find(se.file->from);
        for (std::size_t d = 1; !to && d < m.tab_count(); ++d)   // the nearest terminal, left first
            for (const std::ptrdiff_t k : {-static_cast<std::ptrdiff_t>(d), static_cast<std::ptrdiff_t>(d)}) {
                const std::ptrdiff_t j = static_cast<std::ptrdiff_t>(m.active()) + k;
                if (j >= 0 && j < static_cast<std::ptrdiff_t>(m.tab_count()) && !m.at(static_cast<std::size_t>(j)).file &&
                    !m.at(static_cast<std::size_t>(j)).page()) { to = static_cast<std::size_t>(j); break; }
            }
    } else if (!se.page()) {
        to = m.tabs.find(se.last_file);
    }
    if (!to) return {};
    return update(m, SelectTab{TabIndex{*to}});
}

App::Cmd App::update(Model& m, StepTab st) {
    if (m.tab_count() < 2) return {};
    return update(m, SelectTab{TabIndex{wrap(m.active(), st.step, m.tab_count())}});
}

App::Cmd App::update(Model& m, MoveTab mv) {
    (void)m.tabs.move_active(mv.step);   // no-op at either end
    return {};
}



// ── reordering by drag ─────────────────────────────────────────────────────

App::Cmd App::update(Model& m, TabPress p) {
    (void)update(m, SelectTab{p.tab});   // instantly, like a browser
    m.strip.drag_tab = static_cast<int>(m.active());
    m.strip.drag_dx = m.strip.drag_shift = 0.0f;
    return {};
}

App::Cmd App::update(Model& m, TabDrag d) {
    if (m.strip.drag_tab < 0) return {};
    // by position: the pointer's travel since the press, less the slots the
    // tab has already moved (so the tab stays under the pointer)
    const float tab_w = std::clamp(m.size.x / static_cast<float>(m.tab_count()), 34.0f, std::max(34.0f, m.cfg.tab_width));
    m.strip.drag_dx = d.travel.x() - m.strip.drag_shift;
    // past half a tab: swap with the neighbour (the pill slides after it)
    while (m.strip.drag_dx > tab_w * 0.5f && m.active() + 1 < m.tab_count()) {
        (void)update(m, MoveTab{Step::forward});
        m.strip.drag_shift += tab_w;
        m.strip.drag_dx -= tab_w;
    }
    while (m.strip.drag_dx < -tab_w * 0.5f && m.active() > 0) {
        (void)update(m, MoveTab{Step::backward});
        m.strip.drag_shift -= tab_w;
        m.strip.drag_dx += tab_w;
    }
    m.strip.drag_tab = static_cast<int>(m.active());
    return {};
}

App::Cmd App::update(Model& m, TabRelease) {
    m.strip.drag_tab = -1;
    m.strip.drag_dx = m.strip.drag_shift = 0.0f;
    return {};
}

}  // namespace hand

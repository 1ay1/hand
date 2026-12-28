#pragma once
// hand::cli::checks — the self-test, one suite per feature. Each suite
// drives the app like a user would (keys, clicks, drags, resizes, real shells
// on real ptys) and reports every expectation through Check.

#include "../cli.hpp"

#include <cstdio>
#include <string>

namespace hand::cli::checks {

/// Prints `ok` / `FAIL` per expectation and counts the failures.
class Check {
  public:
    void operator()(bool passed, const char* what) {
        std::printf("  %s  %s\n", passed ? "ok  " : "FAIL", what);
        failures_ += passed ? 0 : 1;
    }
    void operator()(bool passed, const std::string& what) { (*this)(passed, what.c_str()); }
    [[nodiscard]] int failures() const noexcept { return failures_; }

  private:
    int failures_ = 0;
};

/// A suite: drives `rt` (sized `size`) and checks through `ok`.
using Suite = void (*)(Runtime& rt, mayag::Vec2 size, Check& ok);

void pty(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< a real child on a real pty, through toe
void settings_panel(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< the settings panel: open, navigate, edit, close
void every_setting(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< every setting, stepped through the panel, takes effect
void visual_settings(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< visual settings, checked on actual pixels
void terminal_features(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< shell marks, links, search, hints, the minimap, cursor motion
void fish_integration(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< the injected shell integration in a real fish
void resize_fish(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< resize never corrupts: real fish, a drag of sizes
void resize_history(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< the scrollback survives a resize: system shell, real pty
void wide_squeeze(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< wide output squeezed thin and back: no gap above the prompt
void wrap_spaces(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< a real space at a wrap point survives a rewrap
void selection(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< selection, copy mode, paste and its guard
void tab_list(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< Tabs keeps its invariants
void tabs(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< tabs: open, switch, move, drag, close, background output
void panes(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< panes: split, focus, resize, zoom, close; a selection holds under output
void caches_exact(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< every cache draws what a fresh frame draws
void keystroke(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< a typed key's echo leaves nothing animating
void tui_mouse(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< the mouse in a TUI: hover (1003) and drags (1002)
void mac(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< the Mac: command shortcuts, the input method
void theme_editor(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< colours: Oklch maths, bold is bright, the Theme page end to end
void desktop_pair(Runtime& rt, Check& ok);   ///< (in theme_editor) colors.pair: the desktop's light / dark, and the portal client
void config_roundtrip(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< hand.vibe: every row survives save and load
void keep(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< the keeper: tabs outlive their window, resume exactly
void keep_robust(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< ...and nothing a peer or a program does takes it down; upgrades in place
void keep_places(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< ...and relays other computers' tabs as its own (THP §11)
void ssh(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< ssh: the book, the hosts page, ssh tabs, reconnecting, following a host
void ssh_live(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< ...against a real machine (HAND_LIVE_SSH=host; skipped when unset)
void clipboard(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< programs and the clipboard: OSC 52 / 5522 reads, writes, paste events
void view_true(Runtime& rt, mayag::Vec2 size, Check& ok);   ///< what is drawn over the cells stays on what it is about

}  // namespace hand::cli::checks

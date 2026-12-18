#pragma once
// hand::model — the window's chrome: the tab strip, the minimap, the settings
// panel, the dialog and the toast. Each owns its eased 0..1 `t` and whatever
// it must remember between frames; the widgets themselves live in mayag.

#include <hand/core/palette.hpp>
#include <hand/core/types.hpp>

#include <mayag/widget/settings_panel.hpp>
#include <mayag/widget/tab_strip.hpp>
#include <mayag/widget/term_dialog.hpp>
#include <mayag/widget/toast.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hand {

/// The tab strip: shown from the second tab on, easing in.
struct StripModel {
    mayag::dsl::TabStripMotion motion;     ///< the sliding pill
    float  t = 0.0f;                       ///< the strip, 0..1
    float  switch_t = 1.0f;                ///< the content's slide on a tab switch, 0..1
    int    switch_dir = 0;                 ///< -1 came from the right, +1 from the left
    int    drag_tab = -1;                  ///< a tab being dragged to reorder (-1: none)
    float  drag_dx = 0.0f;                 ///< the pointer's offset from the dragged tab's slot
    float  drag_shift = 0.0f;              ///< slots the tab moved this drag, in px (travel - shift = drag_dx)
    bool   show_numbers = false;           ///< alt held: alt+N hints on the tabs
    double numbers_at = -10.0;
};

/// The scrollback minimap: open while the pointer is near the right edge.
struct MinimapModel {
    bool  open = false;
    float width = 14.0f;                   ///< eased toward rest / open width
    float hover_y = -1.0f;                 ///< pointer over it (terminal y), -1 = not
    float peek_t = 0.0f;                   ///< the peek card, 0..1
};

/// The settings (ctrl+,), a tab: settings_panel owns the interaction, we own
/// its state. No easing of its own: the tab switch is the motion.
/// The Theme page: which colour is being edited, the picker's place, a
/// field being typed, and the edits to step back through.
struct ThemeEditor {
    int   slot = 17;                    ///< theme::Slot: 0..15 ANSI, then fg bg cursor ...; the paper first
    float h = 0.0f, s = 0.0f, v = 0.0f; ///< the picker in Okhsv: kept, so a grey keeps the hue it was dragged at
    std::uint64_t rolls = 0;            ///< schemes generated so far (each one's seed)
    std::string generated;              ///< the name the last generated scheme was given (it is renamed as it is rolled again)
    enum class Field : std::uint8_t { none, hex, name } field = Field::none;
    std::string draft;                  ///< what is typed into `field`
    std::vector<Palette> undo, redo;    ///< the theme's palettes before each edit (and after each undo)
    std::size_t undo_of = ~std::size_t{0};   ///< the scheme they belong to
    bool  dragging = false;             ///< a slider or the plane is held: one undo step for the whole drag
};

struct SettingsModel {
    bool                           open = false;
    mayag::dsl::SettingsPanelState ui;
    ThemeEditor                    theme;
};

/// A typeface menu row's face, in a preview role: which family, and whether
/// it is in the font stack yet (the row is set in it from then on).
struct FontPreview {
    std::string family;
    bool        ready = false;
};

/// The confirmation dialog: one question at a time.
struct Ask {
    enum class Kind : std::uint8_t { paste, close_tab, quit };
    Kind        kind = Kind::paste;
    /// close_tab: which tab, by identity -- while the question is
    /// up, tabs close (a shell exits, a link drops) and move, so a position
    /// would name another tab, or none (a crash reading a freed session)
    SessionId   sid = kNoSession;
    bool        pane = false;       ///< close_tab: only that pane of a split tab
    std::size_t focus = 0;          ///< the focused action (0 = cancel)
    bool        remember = false;   ///< "don't ask again" ticked
    std::string paste;              ///< paste: what is about to be pasted
};

struct DialogModel {
    std::optional<Ask>                 ask;    ///< engaged: a question is open
    float                              t = 0.0f;   ///< 0..1, eased toward ask.has_value()
    Ask                                was;    ///< the last question asked (drawn while it fades out)
};

/// One notice at a time, in the corner. It leaves on a timer (ToastExpired,
/// scheduled by the update seam when `serial` moves), not by frames watching
/// a clock: a toast is still, so showing it costs one frame, not 3 s of them.
struct ToastModel {
    std::optional<mayag::dsl::Toast> card;
    std::uint64_t                    serial = 0;   ///< bumped by every new toast (++m.toast.serial)
    static constexpr int             kShowMs = 3000;
};

}  // namespace hand

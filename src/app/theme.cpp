// hand::App — the settings' Theme page (view/theme_editor.cpp): picking a
// colour, the Oklch picker, the hex and name fields, the tools, undo.
// Editing a catalogue scheme first makes a theme of your own from it
// (theme_to_edit); every change goes out through apply(), so the terminals,
// the chrome and the page itself recolour live.

#include "detail.hpp"

#include <hand/config/theme.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>

namespace hand {

using namespace detail;
namespace th = hand::theme;
using mayag::dsl::Toast;

namespace {

/// The picker's place from the slot's colour: a grey keeps the hue the
/// picker had, so dragging chroma back up returns to it.
void sync_picker(ThemeEditor& ed, const Palette& p) {
    const th::Hsv v = th::hsv_of(th::slot_get(p, ed.slot), ed.h);
    ed.h = v.h;
    ed.s = v.s;
    ed.v = v.v;
}

constexpr std::size_t kUndoDepth = 200;

}  // namespace

App::Cmd App::update(Model& m, ThemeAct a) {
    using D = ThemeAct::Do;
    auto& ed = m.settings.theme;
    const Config before = m.cfg;
    ed.slot = std::clamp(ed.slot, 0, static_cast<int>(th::kSlots) - 1);
    if (a.what != D::hsv) ed.dragging = false;   // a drag or a run of nudges ends at anything else
    // the theme in use, made editable; its palette before the edit kept for undo
    const auto edit = [&](auto&& change, bool snapshot = true) {
        UserTheme& t = theme_to_edit(m.cfg);
        if (const std::size_t now = scheme_in_use(m.cfg); ed.undo_of != now) {   // another theme: its own history
            ed.undo.clear(); ed.redo.clear(); ed.undo_of = now;
        }
        if (snapshot) {
            ed.undo.push_back(t.pal);
            if (ed.undo.size() > kUndoDepth) ed.undo.erase(ed.undo.begin());
            ed.redo.clear();
        }
        change(t.pal);
        th::settle(t.pal);
    };
    const auto base_palette = [&]() -> std::optional<Palette> {
        const UserTheme* t = theme_in_use(m.cfg);
        const int b = t ? preset_find(t->base) : -1;
        if (b < 0) return std::nullopt;
        return preset_palette(static_cast<std::size_t>(b));
    };
    switch (a.what) {
        case D::paste:
            return mayag::ReadClipboard<Msg>{[](std::string s) -> Msg { return ThemeAct{.what = D::import, .text = std::move(s)}; }};
        case D::copy: {
            const UserTheme* t = theme_in_use(m.cfg);
            const std::string name = t ? t->name : std::string{preset_name(scheme_in_use(m.cfg))};
            m.toast.card = Toast{.title = "Copied " + name, .body = "as hand.vibe's themes { } block: paste it into a hand.vibe, or back here",
                                 .kind = Toast::Kind::info};
            ++m.toast.serial;
            return mayag::WriteClipboard{th::to_vibe(name, t ? std::string_view{t->base} : std::string_view{}, m.palette)};
        }
        case D::import: {
            const auto got = th::parse_scheme(a.text);
            if (!got) {
                m.toast.card = Toast{.title = "No scheme on the clipboard",
                                     .body = "copy a scheme from kitty, Ghostty, Alacritty, Windows Terminal, Xresources, base16, "
                                             "an .itermcolors file or hand.vibe, then paste",
                                     .kind = Toast::Kind::error};
                ++m.toast.serial;
                return {};
            }
            const std::string name = theme_name_free(m.cfg, got->name.empty() ? std::string{"Imported"} : got->name);
            m.cfg.themes.push_back(UserTheme{.name = name, .base = {}, .pal = got->pal});
            set_scheme_in_use(m.cfg, preset_count() + m.cfg.themes.size() - 1);
            ed.undo.clear(); ed.redo.clear();
            m.toast.card = Toast{.title = "Imported " + name, .body = "read as " + got->format + "; every colour is yours to edit",
                                 .kind = Toast::Kind::info};
            ++m.toast.serial;
            apply(m, before);
            sync_picker(ed, m.palette);
            return {};
        }
        case D::randomize: case D::from_colour: {
            // a new scheme, live, a theme of its own (named by the generator); rolling again
            // recolours that one theme rather than piling up new ones
            const bool light = a.slot == 0 ? false : a.slot == 1 ? true : m.palette.light;
            const std::uint64_t seed = (m.env.entropy ^ 0x5EEDu) + (++ed.rolls) * 0x9E3779B97F4A7C15ull;
            std::optional<float> tint;
            if (a.what == D::from_colour) tint = th::lch_of(th::slot_get(m.palette, ed.slot)).h;
            // each roll the next mood (neon, pastel, duotone ...): two in a row never look alike
            const int mood = static_cast<int>((m.env.entropy % 64 + ed.rolls) % th::mood_count(light));
            th::Generated g = th::generate(seed, light, tint, mood);
            // the theme Randomize made last takes the new colours (one undo step), and the new
            // name; any other theme of one's own (an edited scheme, a paste) is never written over
            UserTheme* t = theme_in_use(m.cfg);
            if (t != nullptr && (ed.generated.empty() || t->name != ed.generated)) t = nullptr;
            if (t != nullptr) {
                if (const std::size_t now = scheme_in_use(m.cfg); ed.undo_of != now) { ed.undo.clear(); ed.redo.clear(); ed.undo_of = now; }
                ed.undo.push_back(t->pal);
                if (ed.undo.size() > kUndoDepth) ed.undo.erase(ed.undo.begin());
                ed.redo.clear();
                t->pal = g.pal;
                t->name.clear();   // its own name never counts as taken
                t->name = ed.generated = theme_name_free(m.cfg, g.name);
            } else {
                ed.generated = theme_name_free(m.cfg, g.name);
                m.cfg.themes.push_back(UserTheme{.name = ed.generated, .base = {}, .pal = g.pal});
                set_scheme_in_use(m.cfg, preset_count() + m.cfg.themes.size() - 1);
                ed.undo.clear(); ed.redo.clear();
                ed.undo_of = scheme_in_use(m.cfg);
            }
            apply(m, before);
            sync_picker(ed, m.palette);
            return {};
        }
        default: break;
    }
    switch (a.what) {
        case D::pick:
            ed.slot = std::clamp(a.slot, 0, static_cast<int>(th::kSlots) - 1);
            ed.field = ThemeEditor::Field::none;
            sync_picker(ed, m.palette);
            return {};
        case D::hsv: {
            // a drag is one undo step: the palette before it, kept at its first move
            const bool first = !ed.dragging;
            ed.dragging = a.held;
            ed.h = std::fmod(std::fmod(a.h, 360.0f) + 360.0f, 360.0f);
            ed.s = std::clamp(a.s, 0.0f, 1.0f);
            ed.v = std::clamp(a.v, 0.0f, 1.0f);
            const std::uint32_t rgb = th::rgb_of(th::Hsv{ed.h, ed.s, ed.v});
            edit([&](Palette& p) { th::slot_put(p, ed.slot, rgb); }, first);
            break;
        }
        case D::release: ed.dragging = false; return {};
        case D::set:
            edit([&](Palette& p) { th::slot_put(p, a.slot >= 0 ? a.slot : ed.slot, a.rgb); });
            break;
        case D::follow:
            edit([&](Palette& p) { th::slot_unset(p, a.slot >= 0 ? a.slot : ed.slot); });
            break;
        case D::field:
            ed.field = a.slot == 1 ? ThemeEditor::Field::hex : a.slot == 2 ? ThemeEditor::Field::name : ThemeEditor::Field::none;
            if (ed.field == ThemeEditor::Field::hex) ed.draft.clear();
            if (ed.field == ThemeEditor::Field::name) {
                const UserTheme* t = theme_in_use(m.cfg);
                ed.draft = t ? t->name : std::string{preset_name(scheme_in_use(m.cfg))};
            }
            return {};
        case D::type: {
            if (ed.field == ThemeEditor::Field::hex) {
                for (const char ch : a.text)
                    if (std::isxdigit(static_cast<unsigned char>(ch)) && ed.draft.size() < 6)
                        ed.draft.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
                if (ed.draft.size() < 6) return {};
                // six digits: the colour, live; the field stays open
                edit([&](Palette& p) { th::slot_put(p, ed.slot, static_cast<std::uint32_t>(std::stoul(ed.draft, nullptr, 16))); });
                break;
            }
            if (ed.field == ThemeEditor::Field::name)
                for (const char ch : a.text)
                    if (static_cast<unsigned char>(ch) >= 0x20 && ed.draft.size() < 48) ed.draft.push_back(ch);
            return {};
        }
        case D::erase:
            while (!ed.draft.empty() && (static_cast<unsigned char>(ed.draft.back()) & 0xC0) == 0x80) ed.draft.pop_back();
            if (!ed.draft.empty()) ed.draft.pop_back();
            return {};
        case D::commit:
            if (ed.field == ThemeEditor::Field::hex) {
                std::string d = ed.draft;
                if (d.size() == 3) d = {d[0], d[0], d[1], d[1], d[2], d[2]};
                if (d.size() == 6) edit([&](Palette& p) { th::slot_put(p, ed.slot, static_cast<std::uint32_t>(std::stoul(d, nullptr, 16))); });
            } else if (ed.field == ThemeEditor::Field::name) {
                std::string want = ed.draft;
                while (!want.empty() && want.back() == ' ') want.pop_back();
                while (!want.empty() && want.front() == ' ') want.erase(want.begin());
                const UserTheme* now = theme_in_use(m.cfg);
                if (!want.empty() && (!now || now->name != want)) {
                    UserTheme& t = theme_to_edit(m.cfg);
                    t.name = {};   // its own name never counts as taken
                    t.name = theme_name_free(m.cfg, want);
                }
            }
            ed.field = ThemeEditor::Field::none;
            ed.draft.clear();
            break;
        case D::revert_slot:
            if (const auto b = base_palette()) {
                const int s = a.slot >= 0 ? a.slot : ed.slot;
                edit([&](Palette& p) {
                    if (th::slot_set(*b, s)) th::slot_put(p, s, th::slot_get(*b, s));
                    else th::slot_unset(p, s);
                });
            }
            break;
        case D::revert_all:
            if (const auto b = base_palette()) edit([&](Palette& p) { p = *b; });
            break;
        case D::fix_contrast: edit([&](Palette& p) { p = th::fix_contrast(p); }); break;
        case D::brights: edit([&](Palette& p) { p = th::brights_from_normals(p); }); break;
        case D::duplicate: {
            const UserTheme* now = theme_in_use(m.cfg);
            const std::string name = now ? now->name : std::string{preset_name(scheme_in_use(m.cfg))};
            UserTheme t{.name = theme_name_free(m.cfg, name + " copy"), .base = now ? now->base : name, .pal = palette_of(m.cfg)};
            m.cfg.themes.push_back(std::move(t));
            set_scheme_in_use(m.cfg, preset_count() + m.cfg.themes.size() - 1);
            ed.undo.clear(); ed.redo.clear();
            break;
        }
        case D::remove: {
            const std::size_t i = scheme_in_use(m.cfg);
            if (i < preset_count()) return {};
            remove_theme(m.cfg, i - preset_count());   // what picked it (the scheme, the pair): its base scheme
            ed.undo.clear(); ed.redo.clear();
            break;
        }
        case D::undo: case D::redo: {
            auto& from = a.what == D::undo ? ed.undo : ed.redo;
            auto& to = a.what == D::undo ? ed.redo : ed.undo;
            UserTheme* t = theme_in_use(m.cfg);
            if (!t || from.empty() || ed.undo_of != scheme_in_use(m.cfg)) return {};
            to.push_back(t->pal);
            t->pal = from.back();
            from.pop_back();
            break;
        }
        case D::paste: case D::import: case D::copy: case D::randomize: case D::from_colour: return {};   // above
    }
    apply(m, before);
    if (a.what != D::hsv) sync_picker(ed, m.palette);
    return {};
}

App::Cmd App::update(Model& m, Desktop d) {
    if (m.cfg.desktop == d.now) return {};
    const Config before = m.cfg;
    m.cfg.desktop = d.now;
    apply(m, before);   // the pair's side: the other scheme, everywhere, live (and 2031 tells the programs)
    sync_picker(m.settings.theme, m.palette);
    return {};
}

}  // namespace hand

// hand — a terminal, like foot: one window, one shell. toe is the VT engine.
//
//   hand                     open a window running $SHELL
//   hand -e CMD ...          run CMD instead of the shell
//   hand --png out.png       render one frame of a canned screen (src/cli/shots.cpp)
//   hand --headless          the self-test, exit code = failures (src/cli/selftest.cpp)
//   hand keep                be this computer's keeper: the tabs that outlive windows (core/keep.hpp)
//
// main only parses arguments, loads fonts and config, and picks a mode; each
// scripted mode lives in src/cli/.

#include <mayag/core/target.hpp>
#include <hand/app.hpp>
#include <hand/core/shell.hpp>
#include <hand/core/keep.hpp>
#include <hand/core/pty.hpp>

#include "cli/cli.hpp"

#include <filesystem>
#include <thread>
#include <chrono>

#include <hand/config/schemes_gen.hpp>


#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <span>
#include <string_view>
#include <hand/core/platform.hpp>
#include <toe/term/graphics.hpp>
#include <hand/core/codecs.hpp>
#include <csignal>

#if MAYAG_OS_WINDOWS
#  include <windows.h>   // --cat-v puts the console in raw mode
#else
#  include <termios.h>
#  include <unistd.h>
#endif

namespace {

using namespace mayag;

constexpr std::array<std::string_view, 9> kPreferredMono{
    "Lilex Nerd Font Mono", "JetBrainsMono Nerd Font", "JetBrains Mono", "Iosevka", "Berkeley Mono",
    "Geist Mono", "CaskaydiaCove Nerd Font Mono", "Fira Code", "DejaVu Sans Mono"};

/// hand's preferred monospace faces, then the platform's own (SF Mono, Menlo
/// on macOS; Cascadia, Consolas on Windows), so a machine with none of the
/// preferred ones installed still gets a monospace grid, never the UI font.
std::vector<std::string_view> mono_candidates() {
    std::vector<std::string_view> v{kPreferredMono.begin(), kPreferredMono.end()};
    for (auto f : typo::system::mono_font_families())
        if (std::find(v.begin(), v.end(), f) == v.end()) v.push_back(f);
    return v;
}

/// What hand.vibe chose, for the stack built on mayag's worker while the
/// window opens (font_loader is a plain function: it reads these). Set once
/// in main before the window opens; read once by that build.
std::string g_term_font, g_ui_font;
/// font.fallback as hand.vibe has it ("": kDefaultFallback).
std::string g_term_fallback;

/// What the terminal falls back to before the system's chain when hand.vibe
/// names nothing: the Nerd Font symbols (Ghostty ships them built in), so
/// a prompt's icons draw in any face. Families not installed are skipped.
constexpr std::string_view kDefaultFallback = "Symbols Nerd Font Mono, Symbols Nerd Font";

/// Every family installed, from mayag's font database (no face opened).
std::vector<hand::InstalledFamily> installed_families(bool system) {
    std::vector<hand::InstalledFamily> v;
    if (!system) return v;
    for (const auto& f : typo::system::Database::instance().families()) v.push_back({f.name, f.monospace});
    return v;
}

/// The font stack: the first mono face leads (the chrome is mono too), and
/// only the faces in use now are loaded -- the terminal's (kTermRole) and
/// the interface's (kUiRole). Every other installed family is offered by
/// name and loaded when it is shown or chosen (App: LoadFont, off the UI
/// thread), so start-up costs the same with 10 fonts installed or 1000.
std::shared_ptr<typo::FontStack> load_fonts(bool system) {
    std::shared_ptr<typo::FontStack> s;
    if (!system) {
        s = std::make_shared<typo::FontStack>();
        s->add(typo::lastresort::face());
    } else {
        const auto mono = mono_candidates();
        std::array<std::string_view, 1> lead{mono.back()};
        for (auto cand : mono)
            if (typo::system::Database::instance().first_available(std::array{cand})) { lead[0] = cand; break; }
        startup::mark("  fonts: database");
        // 1024, not the 2048 maximum: the atlas doubles by itself when its
        // working set needs it (Atlas::maintain), and a terminal's glyphs fit
        // in a fraction of 1024². Starting at 2048 cost 4 MB of coverage and,
        // with one emoji in a prompt, 16 MB of colour plane -- twice, CPU and GPU.
        s = typo::system::default_stack(typo::FontConfig{.mode = typo::RenderMode::hybrid, .atlas_size = 1024}, 400,
                                        false, lead);
        startup::mark("  fonts: default stack");
        (void)typo::system::attach_family(*s, FontFamily::mono, mono);
        startup::mark("  fonts: mono family");
        // the chosen faces (App::init resolves the same names against the same
        // lists, so the roles hold what font.family / font.ui say)
        hand::Config c;
        c.font_family_wanted = g_term_font;
        c.ui_font_wanted = g_ui_font;
        const auto ui = typo::system::ui_font_families();
        hand::fill_font_lists(c, installed_families(true), ui);
        (void)hand::resolve_font_family(c);
        if (const auto t = hand::term_font_name(c); !t.empty()) (void)typo::system::attach_loaded(*s, hand::kTermRole, typo::system::load_family(t));
        if (const auto u = hand::ui_font_name(c); !u.empty()) (void)typo::system::attach_loaded(*s, hand::kUiRole, typo::system::load_family(u));
        startup::mark("  fonts: chosen faces");
        // font.fallback: the terminal's own fallbacks, ahead of the system chain
        const auto fb = typo::system::load_fallbacks(g_term_fallback.empty() ? kDefaultFallback : std::string_view{g_term_fallback});
        (void)typo::system::attach_fallbacks(*s, hand::kTermRole, fb);
        (void)typo::system::attach_fallbacks(*s, FontFamily::mono, fb);
        startup::mark("  fonts: fallbacks");
    }
    return s;
}

/// A screen exercising colours, attributes and wide glyphs, for --png/--headless.

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string_view{argv[1]} == "--version") { std::puts("hand " HAND_VERSION); return 0; }
    // ssh asking for a password on a keeper's behalf (SSH_ASKPASS is hand)
    if (hand::keep::is_askpass() && argc <= 2 && (argc < 2 || (argv[1][0] != '-' && std::string_view{argv[1]} != "keep")))
        return hand::keep::askpass(argc, argv);
    // `hand keep`: be this computer's keeper (a THP host, core/keep.hpp) -- no
    // window, no GPU, nothing of the app: just the tabs, outliving every window
    if (argc > 1 && std::string_view{argv[1]} == "keep") return hand::keep::main(argc - 2, argv + 2, HAND_VERSION);
    // inline pictures: toe links no codec. PNG is mayag's (kitty's f=100), o=z
    // its inflater; iTerm2's any-format files add the system's JPEG / WebP / GIF
    toe::term::set_png_decoder([](const std::uint8_t* data, std::size_t len, int& w, int& h, std::vector<std::uint8_t>& rgba) {
        auto img = mayag::imageio::decode_png(std::span<const std::uint8_t>{data, len});
        if (!img.ok()) return false;
        w = img.width;
        h = img.height;
        rgba = std::move(img.rgba);
        return true;
    });
    toe::term::set_zlib_inflater([](const std::uint8_t* data, std::size_t len, std::vector<std::uint8_t>& out) {
        return mayag::imageio::zlib_inflate(std::span<const std::uint8_t>{data, len}, out);
    });
    toe::term::set_frames_decoder([](const std::uint8_t* data, std::size_t len, int& w, int& h,
                                     std::vector<std::vector<std::uint8_t>>& frames, std::vector<int>& delays) {
        const std::span<const std::uint8_t> bytes{data, len};
        if (auto img = mayag::imageio::decode_png(bytes); img.ok()) {
            w = img.width;
            h = img.height;
            frames.assign(1, std::move(img.rgba));
            delays.assign(1, 0);
            return true;
        }
        hand::codecs::Frames f;
        if (!hand::codecs::decode_system(bytes, f)) return false;
        w = f.width;
        h = f.height;
        frames = std::move(f.rgba);
        delays = std::move(f.delay_ms);
        return true;
    });
    if (argc > 1 && std::string_view{argv[1]} == "--glyphs") return hand::cli::glyph_audit();
    enum class Mode { window, png, headless } mode = Mode::window;
    std::string out = "hand.png";
    Vec2 size{960, 600};
    bool size_explicit = false;
    bool system_fonts = true;
    hand::Config cfg;
    std::string shot;
    if (auto r = hand::cli::fixture(argc, argv)) return *r;   // --emit-red, --cat-v
    if (auto r = hand::cli::repro(argc, argv)) return *r;     // --repro-*

    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--png") { mode = Mode::png; if (i + 1 < argc && argv[i + 1][0] != '-') out = argv[++i]; }
        else if (a == "--headless") mode = Mode::headless;
        else if (a == "--last-resort") system_fonts = false;
        else if (a == "--size" && i + 1 < argc) { std::sscanf(argv[++i], "%fx%f", &size.x, &size.y); size_explicit = true; }
        else if (a == "--font-size" && i + 1 < argc) cfg.font_size = std::strtof(argv[++i], nullptr);
        else if (a == "-e" && i + 1 < argc) cfg.shell_cli = argv[++i];
        // --tabs-of MACHINE: a window of that machine's tabs (the tabs page's "in a new window")
        else if (a == "--tabs-of" && i + 1 < argc) cfg.tabs_of = argv[++i];
        // --tab ADDRESS#ID: a window of that tab (the tabs page's "in a new window"); once per tab
        else if (a == "--tab" && i + 1 < argc) cfg.tabs_pick.emplace_back(argv[++i]);
        else if (a == "--shot" && i + 1 < argc) shot = argv[++i];
        else if (a == "--bench") { mode = Mode::png; shot = "bench"; }
        else if (a == "--motion") { mode = Mode::png; shot = "motion"; if (cfg.shell_cli.empty()) { cfg.shell_cli = hand::self_exe(); cfg.shell_args = {"--cat"}; } }
        // --snap [CMD]: CMD (or the shell) run for real and photographed over time (HAND_SNAP_*, see shots.cpp)
        else if (a == "--snap") { mode = Mode::png; shot = "snap"; if (i + 1 < argc && argv[i + 1][0] != '-') cfg.shell_cli = argv[++i]; }
        else if (a == "--idle") { mode = Mode::png; shot = "idle"; if (i + 1 < argc && argv[i + 1][0] != '-') cfg.shell_cli = argv[++i]; }
        // --echo / --flood default to hand's own `cat` / `yes` (src/cli/fixtures.cpp): the same
        // program on every OS, no coreutils needed; argv given split, so a path with spaces is fine.
        else if (a == "--echo") { mode = Mode::png; shot = "echo"; if (i + 1 < argc && argv[i + 1][0] != '-') cfg.shell_cli = argv[++i]; else { cfg.shell_cli = hand::self_exe(); cfg.shell_args = {"--cat"}; } }
        else if (a == "--flood") { mode = Mode::png; shot = "flood"; if (i + 1 < argc && argv[i + 1][0] != '-') cfg.shell_cli = argv[++i]; else { cfg.shell_cli = hand::self_exe(); cfg.shell_args = {"--yes"}; } }
        // --drag: the system shell prints numbered lines, the window is dragged through sizes the
        // way a person drags it (frames, the real resize path), and nothing may be lost or doubled
        else if (a == "--drag") { mode = Mode::png; shot = "drag"; }
        // --replay FILE: a captured byte stream (zero, an inline TUI) through the whole app, every frame checked
        else if (a == "--replay" && i + 1 < argc) { mode = Mode::png; shot = std::string{"replay:"} + argv[++i]; }
        // --scrollback: headless; history filled to the limit (HAND_SB_LINES, default 100k) with an
        // agent's output, then every interaction timed. Never opens a window.
        else if (a == "--scrollback") { mode = Mode::png; shot = "scrollback"; }
    }
    startup::mark("hand: main");
    if (mode == Mode::window) mayag::gpu_prestart();   // ~100 ms of device bring-up, overlapped with all below
    // The window (GPU, fonts) path loads fonts on mayag's worker while the
    // window opens and the GPU comes up; scripted runs need them now.
    // Scripted runs load fonts now; a window loads them on mayag's worker
    // while it opens (each mode gets its fonts as data, see App::Flags).
    std::shared_ptr<typo::FontStack> scripted_fonts;
    // Scripted shots in any font: HAND_FONT="DejaVu Sans Mono" (a glyph sheet per font)
    if (const char* fo = std::getenv("HAND_FONT"); fo && *fo && mode != Mode::window) { cfg.font_family_wanted = fo; g_term_font = fo; }
    // ... and with font.fallback / font.cell_width: HAND_FALLBACK="Noto Sans CJK JP" HAND_CELL_WIDTH=1.1
    if (const char* fb = std::getenv("HAND_FALLBACK"); fb && mode != Mode::window) { cfg.font_fallback = fb; g_term_fallback = fb; }
    if (const char* cw = std::getenv("HAND_CELL_WIDTH"); cw && *cw && mode != Mode::window) cfg.cell_width = std::strtof(cw, nullptr);
    if (mode != Mode::window) scripted_fonts = load_fonts(system_fonts);
    if (mode == Mode::window) {
        // the user's hand.vibe; scripted runs use a fixed reference look so they are reproducible
        const std::string problems = hand::config_load(cfg, hand::config_path());
        if (!problems.empty()) std::fprintf(stderr, "hand: %s:\n%s", hand::config_path().c_str(), problems.c_str());
        if (!size_explicit && cfg.window_geometry) size = Vec2{cfg.window_geometry->width, cfg.window_geometry->height};
    } else if (shot != "demo") {   // the demo tour is filmed in hand's own defaults
        cfg = hand::reference_config(std::move(cfg));
        // --png / --snap / --flood...: drawn in the user's own hand.vibe, over the reference look (a key
        // the file lacks keeps the reference). Read only: a scripted run's Env has no config path, so
        // nothing it does can save (cli/env.cpp, fx::save_config). --headless stays the fixed reference,
        // and so does --last-resort (the test suite: a result must not depend on one person's file).
        if (mode == Mode::png && system_fonts) {
            auto cli = cfg.shell_cli;
            auto args = cfg.shell_args;   // --snap CMD / --echo / --flood: the program is the command line's
            const std::string problems = hand::config_load(cfg, hand::config_path());
            if (!problems.empty()) std::fprintf(stderr, "hand: %s:\n%s", hand::config_path().c_str(), problems.c_str());
            if (!cli.empty()) { cfg.shell_cli = std::move(cli); cfg.shell_args = std::move(args); }
        }
    }
    // HAND_PREVIEW_CONFIG=file: a scripted run (--snap, a shot, the demo) drawn in that hand.vibe's look
    if (const char* pv = std::getenv("HAND_PREVIEW_CONFIG"); pv && *pv && mode != Mode::window) {
        auto cli = cfg.shell_cli;
        auto args = cfg.shell_args;   // --snap CMD: the program is the command line's, not the file's
        const std::string problems = hand::config_load(cfg, pv);
        if (!problems.empty()) std::fprintf(stderr, "hand: %s:\n%s", pv, problems.c_str());
        if (!cli.empty()) { cfg.shell_cli = std::move(cli); cfg.shell_args = std::move(args); }
    }
    startup::mark("hand: config loaded");
    cfg.demo = mode != Mode::window && shot != "snap" && shot != "flood" && shot != "echo" && shot != "idle" && shot != "drag" && shot != "scrollback" && shot != "demo";
    if (shot == "scrollback") cfg.scrollback = std::getenv("HAND_SB_LINES") ? static_cast<float>(std::atoi(std::getenv("HAND_SB_LINES"))) : 100000.0f;
    // Scripted shots in any colour scheme: HAND_SCHEME="Clu" (by name).
    if (const char* sch = std::getenv("HAND_SCHEME"); sch && *sch && mode != Mode::window)
        for (std::size_t k = 0; k < hand::presets::all.size(); ++k)
            if (hand::presets::all[k].name == sch) { cfg.scheme = static_cast<int>(k); break; }
    if (const char* mc = std::getenv("HAND_MIN_CONTRAST"); mc && *mc && mode != Mode::window) cfg.min_contrast = std::strtof(mc, nullptr);
    // Scripted shots with font.features / font.ligatures: HAND_FEATURES="ss01 -calt" HAND_LIGATURES=0
    if (const char* fe = std::getenv("HAND_FEATURES"); fe && mode != Mode::window) cfg.font_features = fe;
    if (const char* li = std::getenv("HAND_LIGATURES"); li && *li && mode != Mode::window) cfg.font_ligatures = *li != '0';
    // ... and font.antialias / font.look: HAND_ANTIALIAS=0|1|2 HAND_LOOK=0|1
    if (const char* aa = std::getenv("HAND_ANTIALIAS"); aa && *aa && mode != Mode::window) cfg.font_antialias = std::clamp(*aa - '0', 0, 2);
    if (const char* lk = std::getenv("HAND_LOOK"); lk && *lk && mode != Mode::window) cfg.font_look = std::clamp(*lk - '0', 0, 1);
    // ... and a scheme pair's side: HAND_APPEARANCE=light|dark (scripted runs never ask the desktop)
    if (const char* ap = std::getenv("HAND_APPEARANCE"); ap && *ap && mode != Mode::window)
        cfg.desktop = std::string_view{ap} == "light" ? hand::Appearance::light : hand::Appearance::dark;
    // every installed family, for the font menus (the database is cached:
    // ~10 ms, no face opened); the chosen ones the stack is built with
    const auto system_ui = typo::system::ui_font_families();
    hand::fill_font_lists(cfg, installed_families(system_fonts), system_ui);
    if (const char* fo = std::getenv("HAND_FONT"); fo && *fo && mode != Mode::window) cfg.font_family_wanted = fo;
    g_term_font = cfg.font_family_wanted;
    g_ui_font = cfg.ui_font_wanted;
    if (mode == Mode::window) g_term_fallback = cfg.font_fallback;

    // rollback_on_fault off: putting the model back after a throwing update
    // costs a copy of it before EVERY message -- with a 100k-line file or a
    // 50k-file index open, 1-2 ms a key. A throw is still caught and shown;
    // the model stays as update left it.
    AppConfig ac{.title = "hand", .size = size,
                 .screen_position = cfg.window_geometry ? std::optional<Vec2>{Vec2{static_cast<float>(cfg.window_geometry->x), static_cast<float>(cfg.window_geometry->y)}} : std::nullopt,
                 .decorated = cfg.decorations, .transparent = true, .option_as_alt = cfg.option_as_alt,
                 .theme_morph = false, .fonts = scripted_fonts, .log_renderer = false, .rollback_on_fault = false};
    switch (mode) {
        case Mode::window:
            // the fonts load on mayag's worker while the window opens; the
            // App starts from the configuration and those fonts (its Flags)
            ac.font_loader = system_fonts ? +[] { return load_fonts(true); } : +[] { return load_fonts(false); };
            return mayag::run<hand::App>(std::move(ac), [cfg](std::shared_ptr<typo::FontStack> fonts) {
                startup::mark("hand: fonts loaded");
                // colors.pair: the desktop's side before the first frame (no flash of the
                // other scheme); asked here, alongside the fonts, never on the window's path
                hand::Config c = cfg;
                if (c.scheme_pair >= 0) c.desktop = hand::appearance_now(std::chrono::milliseconds{80});
                return hand::App::Flags{std::move(c), std::move(fonts), hand::cli::read_env(false)};
            });
        case Mode::headless:
            return hand::cli::run_scripted(std::move(ac), {cfg, scripted_fonts, hand::cli::read_env(true)}, size, {});
        case Mode::png:
            return hand::cli::run_scripted(std::move(ac), {cfg, scripted_fonts, hand::cli::read_env(true)}, size, hand::cli::Shot{shot, out});
    }
    return 0;
}

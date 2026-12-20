#pragma once
// hand::cli — hand's run modes besides the window, one file each. main.cpp
// parses the arguments and hands over; nothing here is linked into the app
// layer, and the app layer never knows these exist.
//
//   fixtures.cpp   --emit-red, --cat-v           hand as a test fixture on a pty
//   repro.cpp      --repro-narrow[-fish], --repro-resize   resize repros, real shells
//   selftest.cpp   --headless                    the self-test, `ok` / `FAIL` per check
//   shots.cpp      --png --shot NAME, --bench, --flood     a frame to PNG, benchmarks
//   env.cpp        the world a run starts in (App::Flags::env), read once

#include <hand/app.hpp>

#include <mayag/mayag.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace hand::cli {

/// $HOME, $SHELL, the host name, the start directory, hand.vibe's
/// path, the wall clock and a seed. `scripted`: a fixed seed (shots repeat).
[[nodiscard]] Env read_env(bool scripted);

/// The headless runtime every scripted mode drives: mayag's headless_app,
/// behind calls compiled ONCE in runtime.cpp. MSVC instantiates an extern
/// template's inline members anyway, to inline them: every check that called
/// rt.tick() re-optimised the whole host (draw, fonts, layout, the software
/// renderer) -- ~13 s of codegen per file, 670 of the 876 CPU-seconds a mayag
/// header edit cost. Through this class a check compiles a call, not a copy.
class Runtime {
  public:
    using Impl = mayag::headless_app<App>;
    using Host = mayag::window_host<App, mayag::platform::Headless>;
    explicit Runtime(Impl& rt) noexcept : rt_(&rt) {}

    void tick();
    void send(App::Msg m);
    void post(App::Msg m);
    void type(std::string_view s);
    void press_key(mayag::Key k, mayag::Mods m = {});
    void click(std::string_view name);
    void click(std::uint64_t id);
    /// Fold until `done` holds or `budget` runs out (headless_app::settle).
    bool settle(const std::function<bool(const App::Model&)>& done,
                std::chrono::milliseconds budget = std::chrono::milliseconds(2000));

    [[nodiscard]] const App::Model& model() const noexcept;
    [[nodiscard]] mayag::platform::Headless& window() noexcept;
    [[nodiscard]] Host& host() noexcept;
    [[nodiscard]] const mayag::Node& tree() const noexcept;
    [[nodiscard]] std::uint64_t slow_folds() const noexcept;
    [[nodiscard]] std::optional<mayag::Rect> node_rect(std::uint64_t id) const;
    [[nodiscard]] std::optional<mayag::Rect> node_rect(std::string_view name) const;

  private:
    Impl* rt_;
};

/// Open the headless app (flags -> init), hand it to `drive` as a Runtime,
/// close it; drive's result is the exit code. In runtime.cpp: constructing
/// the app instantiates all of it.
[[nodiscard]] int with_runtime(mayag::AppConfig ac, App::Flags flags, const std::function<int(Runtime&)>& drive);

/// A fixture program, when argv asks for one: its exit code.
[[nodiscard]] std::optional<int> fixture(int argc, char** argv);
/// A resize repro, when argv asks for one: 0 = intact, 1 = corrupted.
[[nodiscard]] std::optional<int> repro(int argc, char** argv);
/// The self-test, on a runtime showing the demo screen. Returns the failures.
[[nodiscard]] int selftest(Runtime& rt, mayag::Vec2 size);
/// Stage `shot`, render one frame, write it to `out` (bench / flood print stats).
[[nodiscard]] int shoot(Runtime& rt, mayag::Vec2 size, const std::string& shot, const std::string& out);
/// --shot demo: a scripted tour of hand in a real shell, filmed frame by
/// frame to HAND_DEMO_OUT (src/cli/demo.cpp, tools/demo.sh).
[[nodiscard]] int demo(Runtime& rt, mayag::Vec2 size);
/// hand --glyphs: every glyph agentty and zero draw, in every installed
/// monospace family -- none missing, none off the grid (src/cli/glyphs.cpp).
[[nodiscard]] int glyph_audit();

/// A screenshot request: the scene and the file it goes to.
struct Shot { std::string name; std::string out; };
/// The scripted modes on a headless runtime showing the demo screen: the
/// self-test (no shot) or one shot. Returns the exit code.
[[nodiscard]] int run_scripted(mayag::AppConfig ac, App::Flags flags, mayag::Vec2 size, std::optional<Shot> shot);

/// Has the cursor's motion (and its particles) come to rest?
[[nodiscard]] inline bool motion_settled(const App::Model& m) {
    const auto cur = m.tab().term->cursor();
    return !m.tab().trail.moving && motion::cursor_settled(m.tab().fx, m.cfg.cursor_anim, m.tab().cur_x, m.tab().cur_y,
                                                           static_cast<float>(cur.col), static_cast<float>(cur.row));
}

}  // namespace hand::cli

// Every suite drives one runtime; without these each of the ~25 files that
// name it re-instantiated the whole app host, the jaal kernel and the message
// visitors (most of a 70 s compile). runtime.cpp holds the single instance.
extern template class mayag::headless_app<hand::App>;
extern template class mayag::window_host<hand::App, mayag::platform::Headless>;

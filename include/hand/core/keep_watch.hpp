#pragma once
// hand::keep — what the keeper notices in a tab no window shows.
//
// A tab put away, or left running when the window closed, still finishes its
// build. Nobody is looking, so the keeper says so on the desktop: it follows
// the shell's own marks (OSC 133: C a command's output starts, D;code it
// ended) in the bytes it reads itself, and the title the shell gives the
// command (OSC 0 / 2). Only marks; nothing else is parsed -- the keeper
// stays a pipe, not a terminal.

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hand::keep {

class CommandWatch {
  public:
    using Clock = std::chrono::steady_clock;

    struct Finished {
        int code = 0;
        std::int64_t ms = -1;     ///< how long it ran (-1: it was running already when the watch began)
        std::string title;        ///< the shell's title while it ran ("" if none)
    };

    /// Begin watching after output nobody here read (a window had the tab):
    /// `tail`, its last bytes, says whether a command is running now.
    void begin(std::string_view tail, Clock::time_point now);
    /// The tab's output, as the keeper reads it.
    void feed(std::string_view bytes, Clock::time_point now);
    /// A command that ended since the last take, if it is worth a word:
    /// running when the watch began, or ran at least `min_ms` under it.
    [[nodiscard]] std::optional<Finished> take(std::int64_t min_ms);

    [[nodiscard]] bool running() const noexcept { return running_; }

  private:
    void mark(std::string_view osc, Clock::time_point now);

    enum class State : std::uint8_t { text, esc, osc, osc_esc };
    State state_ = State::text;
    std::string osc_;
    bool running_ = false, inherited_ = false;
    Clock::time_point since_{};
    std::string title_, cmd_title_;
    std::optional<Finished> done_;
};

}  // namespace hand::keep

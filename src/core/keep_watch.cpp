// hand::keep — CommandWatch (include/hand/core/keep_watch.hpp).

#include <hand/core/keep_watch.hpp>

#include <cstdlib>
#include <utility>

namespace hand::keep {

void CommandWatch::begin(std::string_view tail, Clock::time_point now) {
    *this = CommandWatch{};
    feed(tail, now);
    done_.reset();   // what ended in there, a window showed
    if (running_) {
        inherited_ = true;
        since_ = now;
    }
}

void CommandWatch::feed(std::string_view bytes, Clock::time_point now) {
    constexpr std::size_t kMaxOsc = 512;   // a title, a mark: anything longer is not one we want
    for (const char c : bytes) {
        switch (state_) {
            case State::text:
                if (c == '\x1b') state_ = State::esc;
                break;
            case State::esc:
                if (c == ']') {
                    state_ = State::osc;
                    osc_.clear();
                } else if (c != '\x1b') {
                    state_ = State::text;
                }
                break;
            case State::osc:
                if (c == '\a') {
                    mark(osc_, now);
                    state_ = State::text;
                } else if (c == '\x1b') {
                    state_ = State::osc_esc;
                } else if (osc_.size() < kMaxOsc) {
                    osc_ += c;
                }
                break;
            case State::osc_esc:
                if (c == '\\') mark(osc_, now);
                state_ = c == '\x1b' ? State::esc : State::text;
                break;
        }
    }
}

void CommandWatch::mark(std::string_view osc, Clock::time_point now) {
    if (osc.starts_with("0;") || osc.starts_with("2;")) {
        title_ = std::string{osc.substr(2)};
        if (running_) cmd_title_ = title_;   // the shell names the command once it runs (fish, zsh's preexec)
        return;
    }
    if (!osc.starts_with("133;") || osc.size() < 5) return;
    switch (osc[4]) {
        case 'C':   // its output starts: a command runs
            running_ = true;
            inherited_ = false;
            since_ = now;
            cmd_title_ = title_;
            break;
        case 'D':   // ...and ended, with its code
            if (running_) {
                const int code = osc.size() > 6 && osc[5] == ';' ? std::atoi(std::string{osc.substr(6)}.c_str()) : 0;
                done_ = Finished{.code = code,
                                 .ms = inherited_ ? -1 : std::chrono::duration_cast<std::chrono::milliseconds>(now - since_).count(),
                                 .title = cmd_title_};
            }
            running_ = false;
            inherited_ = false;
            break;
        default: break;
    }
}

std::optional<CommandWatch::Finished> CommandWatch::take(std::int64_t min_ms) {
    std::optional<Finished> d = std::exchange(done_, std::nullopt);
    if (d && d->ms >= 0 && d->ms < min_ms) return std::nullopt;
    return d;
}

}  // namespace hand::keep

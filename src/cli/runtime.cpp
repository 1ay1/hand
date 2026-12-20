// The one instantiation of the headless runtime every self-test suite and shot
// drives (see the extern templates and Runtime in cli.hpp): the only file that
// compiles headless_app's bodies.

#include "cli.hpp"

template class mayag::window_host<hand::App, mayag::platform::Headless>;
template class mayag::headless_app<hand::App>;

namespace hand::cli {

void Runtime::tick() { rt_->tick(); }
void Runtime::send(App::Msg m) { rt_->send(std::move(m)); }
void Runtime::post(App::Msg m) { rt_->post(std::move(m)); }
void Runtime::type(std::string_view s) { rt_->type(s); }
void Runtime::press_key(mayag::Key k, mayag::Mods m) { rt_->press_key(k, m); }
void Runtime::click(std::string_view name) { rt_->click(name); }
void Runtime::click(std::uint64_t id) { rt_->click(id); }
bool Runtime::settle(const std::function<bool(const App::Model&)>& done, std::chrono::milliseconds budget) {
    return rt_->settle([&](const App::Model& m) { return done(m); }, budget);
}

const App::Model& Runtime::model() const noexcept { return rt_->model(); }
mayag::platform::Headless& Runtime::window() noexcept { return rt_->window(); }
Runtime::Host& Runtime::host() noexcept { return rt_->host(); }
const mayag::Node& Runtime::tree() const noexcept { return rt_->tree(); }
std::uint64_t Runtime::slow_folds() const noexcept { return rt_->slow_folds(); }
std::optional<mayag::Rect> Runtime::node_rect(std::uint64_t id) const { return rt_->node_rect(id); }
std::optional<mayag::Rect> Runtime::node_rect(std::string_view name) const { return rt_->node_rect(name); }

int with_runtime(mayag::AppConfig ac, App::Flags flags, const std::function<int(Runtime&)>& drive) {
    return mayag::run_headless<App>(std::move(ac), std::move(flags), [&](Runtime::Impl& app) {
        Runtime rt{app};
        return drive(rt);
    });
}

}  // namespace hand::cli

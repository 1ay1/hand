// The one instantiation of the headless runtime every self-test suite and shot
// drives (see the extern templates in cli.hpp).

#include "cli.hpp"

template class mayag::window_host<hand::App, mayag::platform::Headless>;
template class mayag::headless_app<hand::App>;

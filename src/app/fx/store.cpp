// hand::fx — what hand keeps on disk: hand.vibe.

#include "fx.hpp"

namespace hand::fx {

void save_config(Config c, std::string path) {
    if (path.empty()) return;   // a scripted run has no file of its own: it must never write the user's
    (void)config_save(c, path);
}

}  // namespace hand::fx

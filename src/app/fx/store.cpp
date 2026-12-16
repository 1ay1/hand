// hand::fx — what hand keeps on disk: hand.vibe.

#include "fx.hpp"

namespace hand::fx {

void save_config(Config c, std::string path) { (void)config_save(c, path); }

}  // namespace hand::fx

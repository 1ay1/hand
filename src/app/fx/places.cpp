// hand::fx — places: how the machines that keep this window's tabs are
// reached (core/kept_places.cpp does the talking).

#include "fx.hpp"

#include <hand/core/kept.hpp>

namespace hand::fx {

void watch_places(Sink out, std::stop_token st, std::string address) {
    kept::watch_places(address, [&] { return st.stop_requested(); },
                       [&](std::vector<kept::PlaceNow> list) { (void)out.send(App::PlaceNews{std::move(list)}); });
}

void retry_place(Sink /*out*/, std::string address, std::string place) { (void)kept::retry_place(address, place); }
void take_back(Sink /*out*/, std::string address, std::uint64_t tab) { (void)kept::take_back(address, tab); }

}  // namespace hand::fx

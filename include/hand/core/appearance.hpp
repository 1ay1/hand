#pragma once
// hand::appearance — the desktop's light / dark preference.
//
// What a scheme pair follows (colors.pair): the system turns dark at dusk,
// hand turns with it. Read where each desktop keeps it:
//
//   freedesktop  the XDG portal's org.freedesktop.appearance color-scheme
//                (GNOME, KDE, Hyprland, sway... with xdg-desktop-portal),
//                over the session bus -- a small D-Bus client of hand's own,
//                no libdbus
//   macOS        AppleInterfaceStyle in the global domain (what "Auto"
//                switches at dusk)
//   Windows      Personalize\AppsUseLightTheme, watched with
//                RegNotifyChangeKeyValue
//
// HAND_APPEARANCE=light|dark overrides all of them (tests, a desktop with
// no say).

#include <chrono>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>

namespace hand {

enum class Appearance : std::uint8_t {
    unknown,   ///< no preference said (or no way to ask): the scheme as picked
    dark,
    light,
};

/// The preference now, waiting at most `patience` for the desktop to answer.
[[nodiscard]] Appearance appearance_now(std::chrono::milliseconds patience = std::chrono::milliseconds{80});

/// Watch it: `seen` gets the preference at once, then every change, until
/// `stop` is requested (checked at least every quarter second). Blocking:
/// run it on a thread of its own (a stream). Returns early only when there
/// is nothing to watch.
void watch_appearance(std::stop_token stop, const std::function<void(Appearance)>& seen);

namespace detail {
/// freedesktop only: the portal watcher on the bus at `bus` ("unix:path=..."),
/// for the self-test's stand-in bus.
void watch_portal(std::stop_token stop, const std::string& bus, const std::function<void(Appearance)>& seen);
}  // namespace detail

}  // namespace hand

// hand::cli::checks — colors.pair: a second scheme for the desktop's other
// side, switched as the desktop turns light or dark; and the freedesktop
// portal client that hears it, against a stand-in session bus.

#include "suites.hpp"
#include "../../app/detail.hpp"

#include <hand/core/appearance.hpp>
#include <hand/core/platform.hpp>

#include <mayag/core/scope.hpp>
#include <mayag/core/target.hpp>

#include <cstdio>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

// the portal client is freedesktop's alone: its stand-in bus is a unix socket
#if !MAYAG_OS_WINDOWS && !MAYAG_OS_APPLE
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>


namespace hand::cli::checks {
namespace {

/// D-Bus marshalling for the stand-in bus, in either byte order.
struct Wire {
    bool big = false;
    std::string b;
    void pad(std::size_t n) { while (b.size() % n) b.push_back('\0'); }
    void u8(std::uint8_t v) { b.push_back(static_cast<char>(v)); }
    void u32(std::uint32_t v) {
        pad(4);
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<char>(v >> (8 * (big ? 3 - i : i)) & 0xFF));
    }
    void str(std::string_view s) { u32(static_cast<std::uint32_t>(s.size())); b.append(s); b.push_back('\0'); }
    void sig(std::string_view s) { u8(static_cast<std::uint8_t>(s.size())); b.append(s); b.push_back('\0'); }
};

/// A method return (type 2, to `reply_to`) or a SettingChanged signal (type 4).
std::string message(bool big, std::uint8_t type, std::uint32_t serial, std::uint32_t reply_to, std::string_view signature,
                    const std::function<void(Wire&)>& body) {
    Wire bw{big, {}};
    body(bw);
    Wire m{big, {}};
    m.u8(big ? 'B' : 'l'); m.u8(type); m.u8(0); m.u8(1);
    m.u32(static_cast<std::uint32_t>(bw.b.size()));
    m.u32(serial);
    m.u32(0);
    const auto field = [&](std::uint8_t code, char t, std::string_view v) {
        m.pad(8); m.u8(code); m.sig(std::string_view{&t, 1});
        if (t == 'g') m.sig(v); else m.str(v);
    };
    if (reply_to) { m.pad(8); m.u8(5); m.sig("u"); m.u32(reply_to); }
    if (type == 4) {
        field(1, 'o', "/org/freedesktop/portal/desktop");
        field(2, 's', "org.freedesktop.portal.Settings");
        field(3, 's', "SettingChanged");
    }
    field(8, 'g', signature);
    Wire len{big, {}};
    len.u32(static_cast<std::uint32_t>(m.b.size() - 16));
    m.b.replace(12, 4, len.b);
    m.pad(8);
    return m.b + bw.b;
}

std::string changed(bool big, std::uint32_t serial, std::string_view ns, std::string_view key, std::uint32_t v) {
    return message(big, 4, serial, 0, "ssv", [&](Wire& w) { w.str(ns); w.str(key); w.sig("u"); w.u32(v); });
}

/// The portal client against a stand-in session bus: a thread answers as
/// the bus would; the client runs here until it has heard three things.
void portal_check(Check& ok) {
    const std::string path = (std::filesystem::temp_directory_path() / ("hand-bus-" + std::to_string(hand::self_pid()))).string();
    std::filesystem::remove(path);
    const int lfd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    std::snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path.c_str());
    const bool listening = lfd >= 0 && ::bind(lfd, reinterpret_cast<const sockaddr*>(&sa), sizeof sa) == 0 && ::listen(lfd, 1) == 0;
    std::vector<Appearance> seen;
    // `asked`: what the client sent
    const std::string asked = mayag::scope([&](mayag::Nursery& n) {
    auto bus = n.spawn([](int lfd, bool listening) -> std::string {
        pollfd p{lfd, POLLIN, 0};
        if (!listening || ::poll(&p, 1, 3000) <= 0) return {};
        const int fd = ::accept(lfd, nullptr, nullptr);
        if (fd < 0) return {};
        std::string got;
        const auto read_until = [&](std::string_view what) {
            char buf[4096];
            pollfd q{fd, POLLIN, 0};
            while (got.find(what) == std::string::npos && ::poll(&q, 1, 2000) > 0) {
                const ssize_t n = ::read(fd, buf, sizeof buf);
                if (n <= 0) return;
                got.append(buf, static_cast<std::size_t>(n));
            }
        };
        read_until("\r\n");
        const std::string okline = "OK 0123456789abcdef0123456789abcdef\r\n";
        (void)!::write(fd, okline.data(), okline.size());
        read_until("ReadOne");
        std::string out;
        out += message(false, 2, 10, 3, "v", [](Wire& w) { w.sig("u"); w.u32(2); });   // ReadOne: prefer light
        out += changed(true, 11, "org.freedesktop.appearance", "color-scheme", 1);       // big-endian: dark
        out += changed(false, 12, "org.freedesktop.appearance", "accent-color", 2);      // another key: ignored
        out += changed(false, 13, "org.gnome.desktop.interface", "color-scheme", 2);     // another namespace: ignored
        out += changed(false, 14, "org.freedesktop.appearance", "color-scheme", 2);      // light again
        (void)!::write(fd, out.data(), out.size());
        pollfd q{fd, POLLIN, 0};
        (void)::poll(&q, 1, 3000);   // until the client hangs up (bounded: then the client sees the bus go)
        ::close(fd);
        return got;
    }, lfd, listening);
    std::stop_source enough;
    hand::detail::watch_portal(enough.get_token(), "unix:path=" + path + ",guid=0123", [&](Appearance a) {
        seen.push_back(a);
        if (seen.size() >= 3) enough.request_stop();
    });
    return bus.join();
    });
    if (lfd >= 0) ::close(lfd);
    std::filesystem::remove(path);
    ok(listening && asked.find("BEGIN\r\n") != std::string::npos && asked.find("AddMatch") != std::string::npos &&
           asked.find("org.freedesktop.portal.Settings") != std::string::npos,
       "the portal client: SASL, Hello, a match for SettingChanged, ReadOne");
    ok(seen == std::vector<Appearance>{Appearance::light, Appearance::dark, Appearance::light},
       "it hears the answer and each change (either byte order), and nothing else");
}

}  // namespace
}  // namespace hand::cli::checks
#else
namespace hand::cli::checks {
namespace {
void portal_check(Check&) {}   // macOS and Windows read a preference, not a bus
}  // namespace
}  // namespace hand::cli::checks
#endif

namespace hand::cli::checks {

using namespace mayag;

void desktop_pair(Runtime& rt, Check& ok) {
    // ── the rule: the pair is drawn while the desktop is on its side ──
    {
        Config c = reference_config();
        const int mocha = preset_find("Catppuccin Mocha"), latte = preset_find("Catppuccin Latte"), frappe = preset_find("Catppuccin Frappe");
        c.scheme = mocha;
        c.scheme_pair = latte;
        ok(mocha >= 0 && latte >= 0 && frappe >= 0 && scheme_in_use(c) == static_cast<std::size_t>(mocha), "a pair, the desktop silent: the scheme");
        c.desktop = Appearance::light;
        ok(scheme_in_use(c) == static_cast<std::size_t>(latte) && pair_in_use(c), "the desktop turns light: the light one of the pair");
        c.desktop = Appearance::dark;
        ok(scheme_in_use(c) == static_cast<std::size_t>(mocha) && !pair_in_use(c), "and dark: back");
        c.scheme_pair = frappe;
        c.desktop = Appearance::light;
        ok(scheme_in_use(c) == static_cast<std::size_t>(mocha), "two dark schemes: no switch (nothing light to switch to)");
        c.scheme_pair = latte;
        set_scheme_in_use(c, static_cast<std::size_t>(preset_find("GitHub Light Default")));
        ok(c.scheme == mocha && preset_name(static_cast<std::size_t>(c.scheme_pair)) == "GitHub Light Default",
           "picking a scheme while the pair is up changes the pair, not the dark one");
        const auto specs = setting_specs(c);
        const auto row = std::ranges::find_if(specs, [](const auto& s) { return s.key == "pair"; });
        ok(row != specs.end() && row->options[static_cast<std::size_t>(row->value)] == "Catppuccin Mocha" &&
               row->hint.find("light") != std::string::npos,
           "the pair row shows the other one (the dark one, while it is light)");
        // hand.vibe holds what was set, whatever the desktop is doing
        const std::string path = (std::filesystem::temp_directory_path() / ("hand-pair-" + std::to_string(hand::self_pid()) + ".vibe")).string();
        const bool saved = config_save(c, path);
        Config back = reference_config();
        back.desktop = Appearance::light;
        const std::string problems = config_load(back, path);
        std::filesystem::remove(path);
        ok(saved && problems.empty() && back.scheme == c.scheme && back.scheme_pair == c.scheme_pair && back.desktop == Appearance::light,
           "hand.vibe keeps colors.scheme and colors.pair as set, not as the desktop picks");
        // a theme of one's own in the pair, deleted: its base takes its place
        c.themes.push_back(UserTheme{.name = "Mine", .base = "Catppuccin Latte", .pal = preset_palette(static_cast<std::size_t>(latte))});
        c.themes.push_back(UserTheme{.name = "Other", .base = "", .pal = preset_palette(static_cast<std::size_t>(mocha))});
        c.scheme = static_cast<int>(preset_count() + 1);   // Other
        c.scheme_pair = static_cast<int>(preset_count());  // Mine
        remove_theme(c, 0);
        ok(c.scheme == static_cast<int>(preset_count()) && c.scheme_pair == latte && c.themes.size() == 1,
           "deleting a paired theme: its base is paired; the others' places shift down");
    }
    // ── the app: the desktop says, every terminal recolours ──
    {
        const Config before = rt.model().cfg;
        const int mocha = preset_find("Catppuccin Mocha"), latte = preset_find("Catppuccin Latte");
        rt.send(App::Msg{Edit<App::Model>{[=](App::Model& m) { m.cfg.scheme = mocha; m.cfg.scheme_pair = latte; }}});
        rt.send(App::Msg{App::Desktop{Appearance::dark}});
        ok(rt.model().palette == preset_palette(static_cast<std::size_t>(mocha)), "dark desktop: Mocha");
        rt.send(App::Msg{App::Desktop{Appearance::light}});
        ok(rt.model().palette == preset_palette(static_cast<std::size_t>(latte)) && rt.model().palette.light,
           "the desktop turns light: Latte, live");
        rt.send(App::Msg{App::Desktop{Appearance::dark}});
        ok(rt.model().palette == preset_palette(static_cast<std::size_t>(mocha)), "and back to Mocha at dusk");
        rt.send(App::Msg{Edit<App::Model>{[=](App::Model& m) { m.cfg.scheme = before.scheme; m.cfg.scheme_pair = before.scheme_pair; }}});
        rt.send(App::Msg{App::Desktop{before.desktop}});   // through apply: every terminal back in the suite's scheme
        ok(rt.model().palette == palette_of(before), "no pair: the scheme as before");
        rt.tick();
    }
    portal_check(ok);
}

}  // namespace hand::cli::checks

// nestptr -- a virtual pointer for the ISOLATED test compositor (tools/nest.sh).
// Never point it at your own session: it only speaks Wayland to $WAYLAND_DISPLAY.
//
// Reads commands, one per line, from stdin (feed it `tail -f cmds`):
//   move X Y            absolute, in the output's pixels (extent W H set by `size`)
//   size W H            the output's size (default 1600 1000)
//   wheel N             N notches (negative: up, into history)
//   smooth DY STEPS MS  a trackpad flick: DY pixels over STEPS events MS apart
//   press B / release B 1 left, 2 middle, 3 right
//   sleep MS
#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <unistd.h>

static zwlr_virtual_pointer_manager_v1* mgr = nullptr;
static wl_seat* seat = nullptr;

static void global(void*, wl_registry* r, uint32_t name, const char* iface, uint32_t) {
    if (!std::strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name))
        mgr = static_cast<zwlr_virtual_pointer_manager_v1*>(wl_registry_bind(r, name, &zwlr_virtual_pointer_manager_v1_interface, 1));
    else if (!std::strcmp(iface, wl_seat_interface.name))
        seat = static_cast<wl_seat*>(wl_registry_bind(r, name, &wl_seat_interface, 1));
}
static void global_remove(void*, wl_registry*, uint32_t) {}
static const wl_registry_listener reg{global, global_remove};

static uint32_t now_ms() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint32_t>(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

int main() {
    wl_display* d = wl_display_connect(nullptr);
    if (!d) { std::fprintf(stderr, "nestptr: no display\n"); return 1; }
    wl_registry* r = wl_display_get_registry(d);
    wl_registry_add_listener(r, &reg, nullptr);
    wl_display_roundtrip(d);
    if (!mgr) { std::fprintf(stderr, "nestptr: no virtual pointer manager\n"); return 1; }
    zwlr_virtual_pointer_v1* p = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(mgr, seat);
    wl_display_roundtrip(d);
    std::printf("nestptr: ready\n");
    std::fflush(stdout);
    unsigned w = 1600, h = 1000;
    char line[256];
    while (std::fgets(line, sizeof line, stdin)) {
        char cmd[32] = "";
        double a = 0, b = 0, c = 0;
        const int n = std::sscanf(line, "%31s %lf %lf %lf", cmd, &a, &b, &c);
        if (n < 1) continue;
        const std::string k = cmd;
        if (k == "size") { w = static_cast<unsigned>(a); h = static_cast<unsigned>(b); }
        else if (k == "move") { zwlr_virtual_pointer_v1_motion_absolute(p, now_ms(), static_cast<uint32_t>(a), static_cast<uint32_t>(b), w, h); zwlr_virtual_pointer_v1_frame(p); }
        else if (k == "wheel") {
            const int notches = static_cast<int>(a), dir = notches < 0 ? -1 : 1;
            for (int i = 0; i < std::abs(notches); ++i) {
                zwlr_virtual_pointer_v1_axis_source(p, WL_POINTER_AXIS_SOURCE_WHEEL);
                zwlr_virtual_pointer_v1_axis_discrete(p, now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(15.0 * dir), dir);
                zwlr_virtual_pointer_v1_frame(p);
                wl_display_flush(d);
                usleep(30000);
            }
        } else if (k == "smooth") {
            const int steps = std::max(1, static_cast<int>(b));
            for (int i = 0; i < steps; ++i) {
                zwlr_virtual_pointer_v1_axis_source(p, WL_POINTER_AXIS_SOURCE_FINGER);
                zwlr_virtual_pointer_v1_axis(p, now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(a / steps));
                zwlr_virtual_pointer_v1_frame(p);
                wl_display_flush(d);
                usleep(static_cast<useconds_t>(c * 1000));
            }
            zwlr_virtual_pointer_v1_axis_source(p, WL_POINTER_AXIS_SOURCE_FINGER);
            zwlr_virtual_pointer_v1_axis_stop(p, now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL);
            zwlr_virtual_pointer_v1_frame(p);
        } else if (k == "press" || k == "release") {
            const int bi = static_cast<int>(a);
            const uint32_t btn = bi == 2 ? BTN_MIDDLE : bi == 3 ? BTN_RIGHT : BTN_LEFT;
            zwlr_virtual_pointer_v1_button(p, now_ms(), btn, k == "press" ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
            zwlr_virtual_pointer_v1_frame(p);
        } else if (k == "sleep") {
            usleep(static_cast<useconds_t>(a * 1000));
        }
        wl_display_flush(d);
        wl_display_roundtrip(d);
    }
    zwlr_virtual_pointer_v1_destroy(p);
    wl_display_disconnect(d);
}

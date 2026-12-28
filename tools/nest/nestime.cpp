// nestime -- an input method for the ISOLATED test compositor (tools/nest/session.sh).
// Never point it at your own session: it only speaks Wayland to $WAYLAND_DISPLAY.
//
// Its popup is a 40x20 block of magenta, which the compositor puts at the
// cursor the terminal told it. Prints `ready`, then `on` / `off` as a text
// input takes and leaves it. Reads commands, one per line, from stdin:
//   preedit TEXT        what is being composed so far (nothing: it ends)
//   commit TEXT         typed, and the composition with it
#include <sys/mman.h>
#include <poll.h>
#include <unistd.h>
#include <wayland-client.h>
#include "im2.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

static zwp_input_method_manager_v2* mgr = nullptr;
static wl_seat* seat = nullptr;
static wl_compositor* comp = nullptr;
static wl_shm* shm = nullptr;
static uint32_t serial = 0;
static bool on = false, told = false;

static void global(void*, wl_registry* r, uint32_t name, const char* iface, uint32_t) {
    const auto is = [&](const wl_interface& i) { return !std::strcmp(iface, i.name); };
    if (is(zwp_input_method_manager_v2_interface)) mgr = static_cast<zwp_input_method_manager_v2*>(wl_registry_bind(r, name, &zwp_input_method_manager_v2_interface, 1));
    else if (is(wl_seat_interface)) seat = static_cast<wl_seat*>(wl_registry_bind(r, name, &wl_seat_interface, 1));
    else if (is(wl_compositor_interface)) comp = static_cast<wl_compositor*>(wl_registry_bind(r, name, &wl_compositor_interface, 4));
    else if (is(wl_shm_interface)) shm = static_cast<wl_shm*>(wl_registry_bind(r, name, &wl_shm_interface, 1));
}
static void global_remove(void*, wl_registry*, uint32_t) {}
static const wl_registry_listener reg{global, global_remove};

static void activate(void*, zwp_input_method_v2*) { on = true; }
static void deactivate(void*, zwp_input_method_v2*) { on = false; }
static void surrounding(void*, zwp_input_method_v2*, const char*, uint32_t, uint32_t) {}
static void cause(void*, zwp_input_method_v2*, uint32_t) {}
static void content(void*, zwp_input_method_v2*, uint32_t, uint32_t) {}
static void done(void*, zwp_input_method_v2*) {
    ++serial;
    if (on != told) { std::printf("%s\n", on ? "on" : "off"); std::fflush(stdout); told = on; }
}
static void unavailable(void*, zwp_input_method_v2*) { std::printf("unavailable\n"); std::fflush(stdout); }
static const zwp_input_method_v2_listener iml{activate, deactivate, surrounding, cause, content, done, unavailable};

static void rectangle(void*, zwp_input_popup_surface_v2*, int32_t, int32_t, int32_t, int32_t) {}
static const zwp_input_popup_surface_v2_listener popl{rectangle};

int main() {
    wl_display* d = wl_display_connect(nullptr);
    if (!d) { std::fprintf(stderr, "nestime: no display\n"); return 1; }
    wl_registry* r = wl_display_get_registry(d);
    wl_registry_add_listener(r, &reg, nullptr);
    wl_display_roundtrip(d);
    if (!mgr || !seat || !comp || !shm) { std::fprintf(stderr, "nestime: no input-method manager\n"); return 1; }
    zwp_input_method_v2* im = zwp_input_method_manager_v2_get_input_method(mgr, seat);
    zwp_input_method_v2_add_listener(im, &iml, nullptr);

    constexpr int w = 40, h = 20, bytes = w * h * 4;
    const int fd = memfd_create("nestime", 0);
    if (fd < 0 || ftruncate(fd, bytes) != 0) return 1;
    auto* px = static_cast<uint32_t*>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    for (int i = 0; i < w * h; ++i) px[i] = 0xFFFF00FFu;
    wl_shm_pool* pool = wl_shm_create_pool(shm, fd, bytes);
    wl_buffer* buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
    wl_surface* s = wl_compositor_create_surface(comp);
    zwp_input_popup_surface_v2* pop = zwp_input_method_v2_get_input_popup_surface(im, s);
    zwp_input_popup_surface_v2_add_listener(pop, &popl, nullptr);
    wl_surface_attach(s, buf, 0, 0);
    wl_surface_damage_buffer(s, 0, 0, w, h);
    wl_surface_commit(s);
    wl_display_roundtrip(d);
    std::printf("ready\n");
    std::fflush(stdout);

    std::string in;
    pollfd p[2] = {{wl_display_get_fd(d), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    while (true) {
        wl_display_flush(d);
        if (poll(p, 2, -1) < 0) return 1;
        if ((p[0].revents & (POLLERR | POLLHUP)) != 0) return 0;
        if ((p[0].revents & POLLIN) != 0 && wl_display_dispatch(d) < 0) return 0;
        if ((p[1].revents & (POLLIN | POLLHUP)) == 0) continue;
        char b[512];
        const ssize_t n = read(STDIN_FILENO, b, sizeof b);
        if (n <= 0) return 0;
        in.append(b, static_cast<std::size_t>(n));
        for (std::size_t e; (e = in.find('\n')) != std::string::npos; in.erase(0, e + 1)) {
            const std::string line = in.substr(0, e);
            const std::size_t sp = line.find(' ');
            const std::string text = sp == std::string::npos ? "" : line.substr(sp + 1);
            if (line.starts_with("preedit")) zwp_input_method_v2_set_preedit_string(im, text.c_str(), static_cast<int32_t>(text.size()), static_cast<int32_t>(text.size()));
            else if (line.starts_with("commit")) zwp_input_method_v2_commit_string(im, text.c_str());
            else continue;
            zwp_input_method_v2_commit(im, serial);
        }
    }
}

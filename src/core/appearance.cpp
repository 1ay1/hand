// hand::appearance — the desktop's light / dark preference (appearance.hpp).

#include <hand/core/appearance.hpp>
#include <hand/core/platform.hpp>

#include <mayag/core/target.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

#if MAYAG_OS_WINDOWS
// platform.hpp set the quarantine macros (lean, no min/max); then the Win32 headers, the registry's too
#include <windows.h>
#include <winreg.h>
#elif MAYAG_OS_APPLE
#include <CoreFoundation/CoreFoundation.h>
#else
#include <mayag/core/os.hpp>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#endif

namespace hand {

namespace {

/// HAND_APPEARANCE=light|dark: the answer, whatever the desktop says.
std::optional<Appearance> forced() {
    const char* v = std::getenv("HAND_APPEARANCE");
    if (!v) return std::nullopt;
    const std::string_view s{v};
    if (s == "light") return Appearance::light;
    if (s == "dark") return Appearance::dark;
    return std::nullopt;
}

#if MAYAG_OS_WINDOWS
// ── Windows: HKCU\...\Themes\Personalize AppsUseLightTheme ─────────────────

constexpr const wchar_t* kKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

Appearance read_key(HKEY k) {
    DWORD v = 0, size = sizeof v, type = 0;
    if (RegQueryValueExW(k, L"AppsUseLightTheme", nullptr, &type, reinterpret_cast<BYTE*>(&v), &size) != ERROR_SUCCESS || type != REG_DWORD)
        return Appearance::unknown;
    return v ? Appearance::light : Appearance::dark;
}

Appearance desktop_now(std::chrono::milliseconds) {
    HKEY k{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return Appearance::unknown;
    const Appearance a = read_key(k);
    RegCloseKey(k);
    return a;
}

void desktop_watch(std::stop_token& stop, const std::function<void(Appearance)>& seen) {
    HKEY k{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKey, 0, KEY_READ | KEY_NOTIFY, &k) != ERROR_SUCCESS) { seen(Appearance::unknown); return; }
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Appearance last = read_key(k);
    seen(last);
    while (ev && !stop.stop_requested()) {
        if (RegNotifyChangeKeyValue(k, FALSE, REG_NOTIFY_CHANGE_LAST_SET, ev, TRUE) != ERROR_SUCCESS) break;
        while (!stop.stop_requested() && WaitForSingleObject(ev, 250) == WAIT_TIMEOUT) {}
        if (stop.stop_requested()) break;
        if (const Appearance a = read_key(k); a != last) seen(last = a);
    }
    if (ev) CloseHandle(ev);
    RegCloseKey(k);
}

#elif MAYAG_OS_APPLE
// ── macOS: AppleInterfaceStyle ("Dark", or absent for light) ───────────────

Appearance desktop_now(std::chrono::milliseconds) {
    CFPreferencesAppSynchronize(kCFPreferencesAnyApplication);   // what the system wrote since, not a cached copy
    CFPropertyListRef v = CFPreferencesCopyAppValue(CFSTR("AppleInterfaceStyle"), kCFPreferencesAnyApplication);
    bool dark = false;
    if (v) {
        if (CFGetTypeID(v) == CFStringGetTypeID())
            dark = CFStringCompare(static_cast<CFStringRef>(v), CFSTR("Dark"), kCFCompareCaseInsensitive) == kCFCompareEqualTo;
        CFRelease(v);
    }
    return dark ? Appearance::dark : Appearance::light;
}

void desktop_watch(std::stop_token& stop, const std::function<void(Appearance)>& seen) {
    Appearance last = desktop_now({});
    seen(last);
    // a preference read is microseconds; once a second is plenty. A stop is
    // heard at once: it ends the sleep.
    const plat::Waker wake;
    const std::stop_callback on_stop{stop, [&wake] { wake.signal(); }};
    while (!stop.stop_requested()) {
        (void)plat::wait_readable(wake, -1, 1000);
        if (stop.stop_requested()) break;
        if (const Appearance a = desktop_now({}); a != last) seen(last = a);
    }
}

#else
// ── freedesktop: the XDG settings portal, over the session bus ─────────────
//
// A D-Bus client just big enough for this: SASL EXTERNAL, Hello, an AddMatch
// for the portal's SettingChanged signal, and Settings.ReadOne (Read on
// portals older than 1.15, whose answer is a variant in a variant). Messages
// are marshalled little-endian; replies are read in either byte order.

constexpr std::string_view kPortal = "org.freedesktop.portal.Desktop";
constexpr std::string_view kPath = "/org/freedesktop/portal/desktop";
constexpr std::string_view kSettings = "org.freedesktop.portal.Settings";
constexpr std::string_view kNs = "org.freedesktop.appearance";
constexpr std::string_view kKey = "color-scheme";

Appearance of_scheme(std::uint32_t v) {   // 0 no preference, 1 prefer dark, 2 prefer light
    return v == 1 ? Appearance::dark : v == 2 ? Appearance::light : Appearance::unknown;
}

/// Little-endian D-Bus marshalling; offsets are the message's own.
struct Out {
    std::string b;
    void pad(std::size_t n) { while (b.size() % n) b.push_back('\0'); }
    void u8(std::uint8_t v) { b.push_back(static_cast<char>(v)); }
    void u32(std::uint32_t v) {
        pad(4);
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<char>(v >> (8 * i) & 0xFF));
    }
    void str(std::string_view s) { u32(static_cast<std::uint32_t>(s.size())); b.append(s); b.push_back('\0'); }
    void sig(std::string_view s) { u8(static_cast<std::uint8_t>(s.size())); b.append(s); b.push_back('\0'); }
};

std::string method_call(std::uint32_t serial, std::string_view dest, std::string_view path, std::string_view iface,
                        std::string_view member, std::string_view signature, const std::string& body) {
    Out m;
    m.u8('l'); m.u8(1 /*METHOD_CALL*/); m.u8(0); m.u8(1);
    m.u32(static_cast<std::uint32_t>(body.size()));
    m.u32(serial);
    m.u32(0);   // the header fields' length, filled in below
    const auto field = [&](std::uint8_t code, char type, std::string_view v) {
        m.pad(8);
        m.u8(code);
        m.sig(std::string_view{&type, 1});
        if (type == 'g') m.sig(v); else m.str(v);
    };
    field(1, 'o', path);
    field(2, 's', iface);
    field(3, 's', member);
    field(6, 's', dest);
    if (!signature.empty()) field(8, 'g', signature);
    const auto len = static_cast<std::uint32_t>(m.b.size() - 16);
    for (int i = 0; i < 4; ++i) m.b[12 + static_cast<std::size_t>(i)] = static_cast<char>(len >> (8 * i) & 0xFF);
    m.pad(8);
    return m.b + body;
}

/// Reading a message, in its own byte order.
struct In {
    std::string_view d;
    std::size_t p = 0;
    bool big = false;
    bool ok = true;
    void align(std::size_t n) { p = (p + n - 1) / n * n; if (p > d.size()) ok = false; }
    std::uint8_t u8() {
        if (p + 1 > d.size()) { ok = false; return 0; }
        return static_cast<std::uint8_t>(d[p++]);
    }
    std::uint32_t u32() {
        align(4);
        if (!ok || p + 4 > d.size()) { ok = false; return 0; }
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const auto byte = static_cast<std::uint32_t>(static_cast<unsigned char>(d[p + static_cast<std::size_t>(i)]));
            v |= byte << (8 * (big ? 3 - i : i));
        }
        p += 4;
        return v;
    }
    std::string_view str() {
        const std::uint32_t n = u32();
        if (!ok || p + n + 1 > d.size()) { ok = false; return {}; }
        const std::string_view s = d.substr(p, n);
        p += n + 1;
        return s;
    }
    std::string_view sig() {
        const std::uint8_t n = u8();
        if (!ok || p + n + 1 > d.size()) { ok = false; return {}; }
        const std::string_view s = d.substr(p, n);
        p += n + 1;
        return s;
    }
    /// A variant holding a uint32 -- or a variant holding one (Read's answer).
    std::optional<std::uint32_t> variant_u32(int depth = 0) {
        const std::string_view s = sig();
        if (!ok || depth > 3) return std::nullopt;
        if (s == "u") { const std::uint32_t v = u32(); return ok ? std::optional{v} : std::nullopt; }
        if (s == "v") return variant_u32(depth + 1);
        return std::nullopt;
    }
};

struct Message {
    std::uint8_t type = 0;   // 2 return, 3 error, 4 signal
    std::uint32_t reply_to = 0;
    std::string_view member, iface;
    In body;
};

/// The first whole message in `buf`: its length (0: not all here yet; npos: garbage).
std::size_t parse(std::string_view buf, Message& out) {
    if (buf.size() < 16) return 0;
    In h{buf};
    h.big = buf[0] == 'B';
    if (buf[0] != 'l' && buf[0] != 'B') return std::string_view::npos;
    h.p = 4;
    const std::uint32_t body = h.u32();
    h.p = 12;
    const std::uint32_t fields = h.u32();
    if (body > (1u << 20) || fields > (1u << 16)) return std::string_view::npos;
    const std::size_t head = (16 + static_cast<std::size_t>(fields) + 7) / 8 * 8;
    const std::size_t total = head + body;
    if (buf.size() < total) return 0;
    out = Message{};
    out.type = static_cast<std::uint8_t>(buf[1]);
    In f{buf.substr(0, 16 + fields), 16, h.big};
    while (f.ok && f.p < f.d.size()) {
        f.align(8);
        if (f.p >= f.d.size()) break;
        const std::uint8_t code = f.u8();
        const std::string_view t = f.sig();
        if (t == "u") { const std::uint32_t v = f.u32(); if (code == 5) out.reply_to = v; }
        else if (t == "s" || t == "o") { const std::string_view v = f.str(); if (code == 3) out.member = v; if (code == 2) out.iface = v; }
        else if (t == "g") (void)f.sig();
        else break;   // no other type in a header field
    }
    out.body = In{buf.substr(0, total), head, h.big};
    return total;
}

/// A session-bus connection with the portal's colour scheme asked for.
class Portal {
public:
    ~Portal() { if (fd_ >= 0) ::close(fd_); }

    /// Connect, authenticate, and ask; `watch` also subscribes to changes.
    /// `bus`: a D-Bus address ("unix:path=..."); empty: the session bus.
    bool open(bool watch, std::chrono::milliseconds patience, std::string_view bus = {}) {
        const std::string addr = address(bus);
        if (addr.empty()) return false;
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd_ < 0) return false;
        sockaddr_un sa{};
        sa.sun_family = AF_UNIX;
        const bool abstract = addr[0] == '@';
        const std::string_view name = abstract ? std::string_view{addr}.substr(1) : std::string_view{addr};
        if (name.size() + 1 >= sizeof sa.sun_path) return false;
        std::memcpy(sa.sun_path + (abstract ? 1 : 0), name.data(), name.size());
        // a path ends in its NUL; an abstract name starts with one
        const auto len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + name.size() + 1);
        if (::connect(fd_, reinterpret_cast<const sockaddr*>(&sa), len) != 0) return false;
        // SASL EXTERNAL: the uid, as decimal digits, hex-encoded
        std::string auth{"\0AUTH EXTERNAL ", 15};
        for (const char ch : std::to_string(::getuid())) {
            static constexpr char kHex[] = "0123456789abcdef";
            auth.push_back(kHex[static_cast<unsigned char>(ch) >> 4]);
            auth.push_back(kHex[static_cast<unsigned char>(ch) & 15]);
        }
        auth += "\r\n";
        if (!send(auth)) return false;
        const auto until = std::chrono::steady_clock::now() + patience;
        while (in_.find("\r\n") == std::string::npos)
            if (!fill(until)) return false;
        if (!in_.starts_with("OK")) return false;
        in_.erase(0, in_.find("\r\n") + 2);
        std::string out = "BEGIN\r\n";
        out += method_call(1, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", "", {});
        if (watch) {
            Out rule;
            rule.str("type='signal',interface='org.freedesktop.portal.Settings',member='SettingChanged',"
                     "path='/org/freedesktop/portal/desktop',arg0='org.freedesktop.appearance'");
            out += method_call(2, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch", "s", rule.b);
        }
        out += read_call(kReadOne, "ReadOne");
        return send(out);
    }

    /// Read what has come (waiting until `until`); each answer or change to `seen`.
    /// False when the connection is gone.
    bool pump(std::chrono::steady_clock::time_point until, const std::function<void(Appearance)>& seen) {
        if (!fill(until)) return !dead_;
        for (;;) {
            Message msg;
            const std::size_t n = parse(in_, msg);
            if (n == std::string_view::npos) { dead_ = true; return false; }
            if (n == 0) return true;
            handle(msg, seen);
            in_.erase(0, n);
            if (dead_) return false;
        }
    }

    bool answered() const { return answered_; }

private:
    static constexpr std::uint32_t kReadOne = 3, kRead = 4;
    int fd_ = -1;
    std::string in_;
    bool dead_ = false;
    bool answered_ = false;

    static std::string address(std::string_view given) {
        // DBUS_SESSION_BUS_ADDRESS: "unix:path=/run/user/1000/bus[,guid=...]" (or abstract=, several ';'-separated)
        const char* env = std::getenv("DBUS_SESSION_BUS_ADDRESS");
        if (!given.empty() || (env && *env)) {
            std::string_view all = given.empty() ? std::string_view{env} : given;
            while (!all.empty()) {
                const std::size_t semi = all.find(';');
                std::string_view one = all.substr(0, semi);
                all = semi == std::string_view::npos ? std::string_view{} : all.substr(semi + 1);
                if (!one.starts_with("unix:")) continue;
                one.remove_prefix(5);
                while (!one.empty()) {
                    const std::size_t comma = one.find(',');
                    const std::string_view kv = one.substr(0, comma);
                    one = comma == std::string_view::npos ? std::string_view{} : one.substr(comma + 1);
                    if (kv.starts_with("path=")) return std::string{kv.substr(5)};
                    if (kv.starts_with("abstract=")) return "@" + std::string{kv.substr(9)};
                }
            }
        }
        if (const char* r = std::getenv("XDG_RUNTIME_DIR"); r && *r) return std::string{r} + "/bus";
        return {};
    }

    static std::string read_call(std::uint32_t serial, std::string_view member) {
        Out args;
        args.str(kNs);
        args.str(kKey);
        return method_call(serial, kPortal, kPath, kSettings, member, "ss", args.b);
    }

    bool send(std::string_view bytes) {
        while (!bytes.empty()) {
            const ssize_t w = ::send(fd_, bytes.data(), bytes.size(), MSG_NOSIGNAL);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { dead_ = true; return false; }
            bytes.remove_prefix(static_cast<std::size_t>(w));
        }
        return true;
    }

    /// Wait for bytes until `until`; false on timeout or a closed bus.
    bool fill(std::chrono::steady_clock::time_point until) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        std::array<mayag::os::wait_item, 1> w{{{.h = fd_}}};
        const auto r = mayag::os::wait_once(w, left);
        if (!r || *r == 0) return false;
        char buf[4096];
        const ssize_t n = ::recv(fd_, buf, sizeof buf, 0);
        if (n <= 0) { if (!(n < 0 && errno == EINTR)) dead_ = true; return false; }
        in_.append(buf, static_cast<std::size_t>(n));
        if (in_.size() > (4u << 20)) { dead_ = true; return false; }
        return true;
    }

    void handle(Message& m, const std::function<void(Appearance)>& seen) {
        if ((m.type == 2 || m.type == 3) && (m.reply_to == kReadOne || m.reply_to == kRead)) {
            if (m.type == 3 && m.reply_to == kReadOne) {   // an older portal: Read
                if (!send(read_call(kRead, "Read"))) return;
                return;
            }
            const auto v = m.type == 2 ? m.body.variant_u32() : std::nullopt;
            answered_ = true;
            seen(v ? of_scheme(*v) : Appearance::unknown);
            return;
        }
        if (m.type == 4 && m.member == "SettingChanged" && m.iface == kSettings) {
            In& b = m.body;
            const std::string_view ns = b.str();
            const std::string_view key = b.str();
            if (!b.ok || ns != kNs || key != kKey) return;
            if (const auto v = b.variant_u32()) seen(of_scheme(*v));
        }
    }
};

Appearance desktop_now(std::chrono::milliseconds patience) {
    Portal p;
    if (!p.open(false, patience)) return Appearance::unknown;
    Appearance got = Appearance::unknown;
    const auto until = std::chrono::steady_clock::now() + patience;
    while (!p.answered() && std::chrono::steady_clock::now() < until)
        if (!p.pump(until, [&](Appearance a) { got = a; })) break;
    return got;
}

void desktop_watch(std::stop_token& stop, const std::function<void(Appearance)>& seen, std::string_view bus = {}) {
    Portal p;
    if (!p.open(true, std::chrono::milliseconds{2000}, bus)) { seen(Appearance::unknown); return; }
    Appearance last{};
    bool first = true;
    const auto tell = [&](Appearance a) {
        if (first || a != last) seen(a);
        first = false;
        last = a;
    };
    while (!stop.stop_requested())
        if (!p.pump(std::chrono::steady_clock::now() + std::chrono::milliseconds{250}, tell)) {
            if (first) seen(Appearance::unknown);
            return;
        }
}
#endif

}  // namespace

Appearance appearance_now(std::chrono::milliseconds patience) {
    if (const auto f = forced()) return *f;
    return desktop_now(patience);
}

void watch_appearance(std::stop_token stop, const std::function<void(Appearance)>& seen) {
    if (const auto f = forced()) {   // said once; nothing to watch
        seen(*f);
        return;
    }
    desktop_watch(stop, seen);
}

#if !MAYAG_OS_WINDOWS && !MAYAG_OS_APPLE
void detail::watch_portal(std::stop_token stop, const std::string& bus, const std::function<void(Appearance)>& seen) {
    desktop_watch(stop, seen, bus);
}
#endif

}  // namespace hand

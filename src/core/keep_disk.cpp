// hand::keep::disk -- src/core/keep_disk.hpp says what and why.

#include "keep_disk.hpp"

#include <toe/thp/thp.hpp>

#include <mayag/core/target.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

#if !MAYAG_OS_WINDOWS
#  include <cerrno>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace hand::keep::disk {

namespace fs = std::filesystem;
namespace wire = toe::thp::wire;

namespace {

fs::path state_home() {
    const auto env = [](const char* k) -> std::string {
        const char* v = std::getenv(k);
        return v != nullptr ? std::string{v} : std::string{};
    };
#if MAYAG_OS_WINDOWS
    if (const std::string l = env("LOCALAPPDATA"); !l.empty()) return fs::path{l};
    return {};
#elif MAYAG_OS_APPLE
    if (const std::string h = env("HOME"); !h.empty()) return fs::path{h} / "Library" / "Application Support";
    return {};
#else
    if (const std::string x = env("XDG_STATE_HOME"); !x.empty() && x.front() == '/') return fs::path{x};
    if (const std::string h = env("HOME"); !h.empty()) return fs::path{h} / ".local" / "state";
    return {};
#endif
}

std::string tab_name(std::uint64_t id) { return std::to_string(id) + ".tab"; }

std::uint64_t fnv(std::string_view s) {
    std::uint64_t h = 0xcbf29ce484222325ull;   // FNV-1a: one changed byte always changes it
    for (const char c : s) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return h;
}

/// The bytes in a new file beside `name`: written, not synced, not in its place.
Staged put_new(const std::string& folder, const std::string& name, const std::string& bytes) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path dst = fs::path{folder} / name;
    const fs::path tmp = fs::path{folder} / ("." + name + ".new");
#if MAYAG_OS_WINDOWS
    {
        std::ofstream o{tmp, std::ios::binary | std::ios::trunc};
        if (!o) return {};
        o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        o.flush();
        if (!o) return {};
    }
#else
    (void)::chmod(folder.c_str(), 0700);
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return {};
    std::size_t at = 0;
    while (at < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + at, bytes.size() - at);
        if (n > 0) {
            at += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        ::close(fd);
        (void)::unlink(tmp.c_str());
        return {};
    }
    if (::close(fd) != 0) {
        (void)::unlink(tmp.c_str());
        return {};
    }
#endif
    return Staged{.tmp = tmp.string(), .dst = dst.string()};
}

/// A whole file, or nothing: a new file renamed over the old one.
bool put(const std::string& folder, const std::string& name, const std::string& bytes) {
    const Staged s = put_new(folder, name, bytes);
    return s && commit(s.tmp, s.dst);
}

std::optional<std::string> get(const std::string& folder, const std::string& name) {
    std::ifstream in{fs::path{folder} / name, std::ios::binary};
    if (!in) return std::nullopt;
    std::string s{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    return s;
}

template <class R>
std::optional<R> decode(const std::optional<std::string>& blob) {
    if (!blob) return std::nullopt;
    std::string_view body{*blob};
    std::uint32_t magic = 0, format = 0;
    wire::Reader head{body};
    head.get(magic);
    head.get(format);
    // a newer keeper's folder is not this one's to guess at
    if (magic != kMagic || format == 0 || format > kFormat) return std::nullopt;
    // Since format 2 a file ends in its length and checksum: cut short or
    // damaged, it is no file (its missing tail would read as defaults, a
    // shorter state). Format 1 had no end, and nothing to check -- one that
    // has an end all the same is a newer file with a damaged header.
    const End end = end_of(body);
    if (format >= 2 ? end != End::whole : end != End::none) return std::nullopt;
    // the fields only: a file with fewer of them must not read its end as more
    if (end == End::whole) body.remove_suffix(kEndSize);
    R r;
    wire::Reader in{body};
    in.get_fields(r);
    return r;
}

}  // namespace

std::string folder_for(const std::string& address, const std::string& default_address) {
    if (address.empty() || default_address.empty()) return {};
    // only this user's keepers (`keep`, and `keep-next` beside an old one):
    // a keeper at another address (a test's) keeps nothing unless told where
    const fs::path a{address}, d{default_address};
    if (a.parent_path() != d.parent_path()) return {};
    if (a.stem() != d.stem() && a.stem().string() != d.stem().string() + "-next") return {};
    const fs::path home = state_home();
    if (home.empty()) return {};
    std::string keep = "keep";
#if !MAYAG_OS_WINDOWS
    // The default address follows $XDG_RUNTIME_DIR, the state folder does not:
    // a nested or test session (its own runtime folder, the same home) has a
    // keeper of its own at ITS default address. Sharing the login session's
    // folder, it brought that one's tabs up as its own, dropped the ones it
    // did not know, and left its own to open at the next login.
    const std::string uid = std::to_string(::getuid());
    const fs::path runtime = d.parent_path().lexically_normal();
    if (runtime != fs::path{"/run/user"} / uid / "hand" && runtime != fs::path{"/tmp/hand-" + uid}) {
        std::uint64_t h = 0xcbf29ce484222325ull;   // FNV-1a: the same folder every time
        for (const char c : runtime.string()) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
        keep += '-' + std::to_string(h);
    }
#endif
    return (home / "hand" / keep / a.stem()).string();
}

void seal(std::string& bytes) {
    const std::uint64_t size = bytes.size(), sum = fnv(bytes);
    wire::put(bytes, kEnd);
    wire::put(bytes, size);
    wire::put(bytes, sum);
}

End end_of(std::string_view bytes) {
    if (bytes.size() < kEndSize) return End::none;
    const std::string_view body = bytes.substr(0, bytes.size() - kEndSize);
    std::uint32_t magic = 0;
    std::uint64_t size = 0, sum = 0;
    wire::Reader in{bytes.substr(body.size())};
    in.get(magic);
    in.get(size);
    in.get(sum);
    // the length too: twenty bytes are an end only where one belongs
    if (magic != kEnd || size != body.size()) return End::none;
    return sum == fnv(body) ? End::whole : End::damaged;
}

std::string encode(const Index& i) {
    std::string o;
    wire::put_fields(o, i);
    if (i.format >= 2) seal(o);
    return o;
}
std::string encode(const Tab& t) {
    std::string o;
    wire::put_fields(o, t);
    if (t.format >= 2) seal(o);
    return o;
}

bool write(const std::string& folder, const Index& i) { return !folder.empty() && put(folder, "index", encode(i)); }
bool write(const std::string& folder, const Tab& t) { return !folder.empty() && put(folder, tab_name(t.id), encode(t)); }
Staged stage(const std::string& folder, const Index& i) { return folder.empty() ? Staged{} : put_new(folder, "index", encode(i)); }
Staged stage(const std::string& folder, const Tab& t) { return folder.empty() ? Staged{} : put_new(folder, tab_name(t.id), encode(t)); }

bool commit(const std::string& tmp, const std::string& dst) {
    std::error_code ec;
#if !MAYAG_OS_WINDOWS
    // on disk before it replaces the old one: a power cut keeps one whole
    // state, and a write that failed late (no space, a bad disk) the old one
    int fd = -1;
    do {
        fd = ::open(tmp.c_str(), O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    bool synced = fd >= 0;
    if (synced) {
        int r = 0;
        do {
            r = ::fsync(fd);
        } while (r != 0 && errno == EINTR);
        synced = r == 0 || errno == EINVAL || errno == ENOTSUP;   // (a filesystem without it)
        if (::close(fd) != 0) synced = false;
    }
    if (!synced) {
        fs::remove(tmp, ec);
        return false;
    }
#endif
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

void erase(const std::string& folder, std::uint64_t id) {
    if (folder.empty()) return;
    std::error_code ec;
    fs::remove(fs::path{folder} / tab_name(id), ec);
}

void clear(const std::string& folder) {
    if (folder.empty()) return;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator{folder, ec}) {
        const std::string n = e.path().filename().string();
        if (n == "index" || n.ends_with(".tab") || n.ends_with(".new")) fs::remove(e.path(), ec);
    }
}

void prune(const std::string& folder, const std::vector<std::uint64_t>& keep) {
    if (folder.empty()) return;
    std::error_code ec;
    std::vector<fs::path> gone;
    for (const auto& e : fs::directory_iterator{folder, ec}) {
        const std::string n = e.path().filename().string();
        if (!n.ends_with(".tab")) continue;
        const std::uint64_t id = std::strtoull(n.c_str(), nullptr, 10);
        if (std::ranges::find(keep, id) == keep.end()) gone.push_back(e.path());
    }
    for (const fs::path& p : gone) fs::remove(p, ec);
}

std::optional<Index> read_index(const std::string& folder) { return folder.empty() ? std::nullopt : decode<Index>(get(folder, "index")); }
std::optional<Tab> read_tab(const std::string& folder, std::uint64_t id) {
    auto t = folder.empty() ? std::nullopt : decode<Tab>(get(folder, tab_name(id)));
    if (t && t->id != id) return std::nullopt;
    return t;
}

}  // namespace hand::keep::disk

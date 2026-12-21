// hand::Ring — shared-memory output ring (include/hand/core/ring.hpp).

#include <mayag/core/target.hpp>
#include <hand/core/ring.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>

#if MAYAG_OS_WINDOWS
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#endif

namespace hand {

namespace {

constexpr std::uint64_t kMagic = 0x31676e69'52444e48ull;   // "HNDRing1"

/// The first 64 bytes of the mapping. `end` is touched only through
/// std::atomic_ref: a lock-free 64-bit word is an atomic across processes
/// as much as across threads (the same cache line, the same instruction).
struct Header {
    std::uint64_t magic;
    std::uint64_t cap;
    std::uint64_t end;    ///< bytes before this are written
    std::uint64_t next;   ///< ...and those before this may be being written (end <= next)
    std::uint64_t spare[4];
};
static_assert(sizeof(Header) == 64);
static_assert(std::atomic_ref<std::uint64_t>::is_always_lock_free);

}  // namespace

struct Ring::Impl {
    std::intptr_t h = -1;
    void* base = nullptr;
    std::size_t len = 0;
    /// The capacity, read ONCE (made here, or checked against the mapping
    /// on adopt) and kept in this process: the header is shared memory the
    /// other side can write, and every bound below comes from this, never
    /// from there -- a confused or hostile peer can garble the bytes, not
    /// make this process read or write outside the mapping.
    std::size_t cap = 0;

    [[nodiscard]] Header& head() const noexcept { return *static_cast<Header*>(base); }
    [[nodiscard]] char* data() const noexcept { return static_cast<char*>(base) + sizeof(Header); }
    [[nodiscard]] std::uint64_t end() const noexcept {
        return std::atomic_ref<std::uint64_t>{head().end}.load(std::memory_order_acquire);
    }

    ~Impl() {
#if MAYAG_OS_WINDOWS
        if (base != nullptr) ::UnmapViewOfFile(base);
        if (h != -1) ::CloseHandle(reinterpret_cast<HANDLE>(h));
#else
        if (base != nullptr) ::munmap(base, len);
        if (h >= 0) ::close(static_cast<int>(h));
#endif
    }

    /// Map `h` (whole object). False: not a ring.
    bool map() {
#if MAYAG_OS_WINDOWS
        base = ::MapViewOfFile(reinterpret_cast<HANDLE>(h), FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (base == nullptr) return false;
        MEMORY_BASIC_INFORMATION mi{};
        len = ::VirtualQuery(base, &mi, sizeof mi) != 0 ? mi.RegionSize : 0;
#else
        struct stat st{};
        if (::fstat(static_cast<int>(h), &st) != 0 || st.st_size < static_cast<off_t>(sizeof(Header))) return false;
        len = static_cast<std::size_t>(st.st_size);
        void* p = ::mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, static_cast<int>(h), 0);
        if (p == MAP_FAILED) return false;
        base = p;
#endif
        return len >= sizeof(Header);
    }
};

Ring::Ring() = default;
Ring::~Ring() = default;
Ring::Ring(Ring&&) noexcept = default;
Ring& Ring::operator=(Ring&&) noexcept = default;

Ring Ring::make(std::size_t cap) {
    Ring r;
    auto p = std::make_unique<Impl>();
    const std::size_t len = sizeof(Header) + cap;
#if MAYAG_OS_WINDOWS
    const HANDLE m = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                          static_cast<DWORD>(static_cast<std::uint64_t>(len) >> 32),
                                          static_cast<DWORD>(len & 0xffffffffu), nullptr);
    if (m == nullptr) return r;
    p->h = reinterpret_cast<std::intptr_t>(m);
#else
    int fd = -1;
#  if MAYAG_OS_LINUX
    fd = ::memfd_create("hand-ring", MFD_CLOEXEC);
#  else
    // no memfd: a named object, unlinked the moment it exists (the fd is the only way in)
    static unsigned serial = 0;
    for (int tries = 0; fd < 0 && tries < 8; ++tries) {
        const std::string name = "/hand-ring-" + std::to_string(::getpid()) + "-" + std::to_string(++serial);
        fd = ::shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) (void)::shm_unlink(name.c_str());
    }
    if (fd >= 0) (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
#  endif
    if (fd < 0) return r;
    p->h = fd;
    if (::ftruncate(fd, static_cast<off_t>(len)) != 0) return r;
#endif
    if (!p->map()) return r;
    p->head().magic = kMagic;
    p->head().cap = cap;
    p->cap = cap;
    std::atomic_ref<std::uint64_t>{p->head().end}.store(0, std::memory_order_release);
    std::atomic_ref<std::uint64_t>{p->head().next}.store(0, std::memory_order_release);
    r.p_ = std::move(p);
    return r;
}

Ring Ring::adopt(std::intptr_t handle) {
    Ring r;
    if (handle == -1) return r;
    auto p = std::make_unique<Impl>();
    p->h = handle;
    if (!p->map() || p->head().magic != kMagic || p->head().cap == 0 || p->head().cap > p->len - sizeof(Header)) return r;
    p->cap = static_cast<std::size_t>(p->head().cap);
    r.p_ = std::move(p);
    return r;
}

bool Ring::ok() const noexcept { return p_ != nullptr; }
std::intptr_t Ring::handle() const noexcept { return p_ ? p_->h : -1; }
std::size_t Ring::cap() const noexcept { return p_ ? p_->cap : 0; }
std::uint64_t Ring::end() const noexcept { return p_ ? p_->end() : 0; }
std::uint64_t Ring::first() const noexcept {
    const std::uint64_t e = end();
    return e > cap() ? e - cap() : 0;
}

void Ring::append(std::string_view bytes) noexcept {
    if (!p_ || bytes.empty()) return;
    const std::size_t c = cap();
    if (c == 0) return;
    std::uint64_t e = p_->end();
    if (bytes.size() > c) {   // only the last cap bytes can stay
        e += bytes.size() - c;
        bytes.remove_prefix(bytes.size() - c);
    }
    std::size_t at = static_cast<std::size_t>(e % c);
    const std::size_t first = std::min(bytes.size(), c - at);
    // claim first: a reader that copied what this overwrites sees `next` past it
    std::atomic_ref<std::uint64_t>{p_->head().next}.store(e + bytes.size(), std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(p_->data() + at, bytes.data(), first);
    std::memcpy(p_->data(), bytes.data() + first, bytes.size() - first);
    std::atomic_ref<std::uint64_t>{p_->head().end}.store(e + bytes.size(), std::memory_order_release);
}

bool Ring::copy(std::uint64_t from, std::uint64_t to, std::string& out) const {
    if (!p_ || to < from) return false;
    if (from == to) return true;
    const std::size_t c = cap();
    if (from < first() || to > end()) return false;
    const std::size_t before = out.size();
    const std::size_t n = static_cast<std::size_t>(to - from);
    const std::size_t at = static_cast<std::size_t>(from % c);
    const std::size_t one = std::min(n, c - at);
    out.append(p_->data() + at, one);
    out.append(p_->data(), n - one);
    // the writer may have lapped `from` while we copied: then what we hold is torn
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t next = std::atomic_ref<std::uint64_t>{p_->head().next}.load(std::memory_order_relaxed);
    if (next > c && from < next - c) {
        out.resize(before);
        return false;
    }
    return true;
}

}  // namespace hand

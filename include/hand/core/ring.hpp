#pragma once
// hand::Ring — a tab's output, in memory two processes share (THP §2.3).
//
// The keeper makes one per tab; the window it hands the tab to maps the same
// pages. Whoever reads the pty -- the keeper while no window watches, the
// window while one does -- appends here, so the keeper always holds the
// newest output without a byte crossing a socket: the window's tee is a
// memcpy and one release store, no syscall.
//
//   [ header: magic, cap, end ][ cap bytes, byte at offset o lives at o % cap ]
//
// Offsets count from the tab's start (THP §6). The ring holds [first(), end());
// older bytes were overwritten. ONE writer at a time (the handoff decides
// who); any number of readers, who check after copying that the writer did
// not lap them (copy() says so).
//
// Windows: a pagefile-backed section. POSIX: memfd (Linux) or an unlinked
// shm_open object. Pages are committed as they are written.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace hand {

class Ring {
  public:
    Ring();
    ~Ring();
    Ring(Ring&&) noexcept;
    Ring& operator=(Ring&&) noexcept;
    Ring(const Ring&) = delete;
    Ring& operator=(const Ring&) = delete;

    /// A new ring of `cap` bytes; !ok() when the OS would not give one.
    [[nodiscard]] static Ring make(std::size_t cap);
    /// Map a ring another process made, from a handle passed to this one
    /// (ipc::Conn::take). Takes the handle: it is closed with the Ring.
    [[nodiscard]] static Ring adopt(std::intptr_t handle);

    [[nodiscard]] bool ok() const noexcept;
    /// The OS object to pass on (ipc::Conn::give); the Ring keeps it.
    [[nodiscard]] std::intptr_t handle() const noexcept;
    [[nodiscard]] std::size_t cap() const noexcept;

    /// One past the newest byte (acquire: the bytes before it are visible).
    [[nodiscard]] std::uint64_t end() const noexcept;
    /// The oldest offset still held.
    [[nodiscard]] std::uint64_t first() const noexcept;

    /// Writer only: add `bytes` at end() (release).
    void append(std::string_view bytes) noexcept;
    /// Append [from, to) to `out`. False (and `out` as it was) when part of
    /// it is gone -- before first(), or overwritten while copying.
    bool copy(std::uint64_t from, std::uint64_t to, std::string& out) const;

    struct Impl;
  private:
    std::unique_ptr<Impl> p_;
};

}  // namespace hand

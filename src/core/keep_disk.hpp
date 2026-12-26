#pragma once
// hand::keep::disk -- what a keeper keeps across its own restart (THP §6.1,
// docs/design/persistent-tabs.md §5): every live tab's screen, folder and
// size, the windows' layouts, and the places with how they were reached.
//
// A folder per keeper: `index` (the tab list, layouts, places) and one file
// per tab (`<id>.tab`), so a busy tab rewrites only itself. Every write is
// a new file renamed over the old one (fsync'd first): a power cut leaves
// the last whole state, never half of one. Each file ends in its length and
// a checksum (format 2): one cut short or damaged reads as no file, never as
// a shorter state. Owner-only. THP's own codec, so a newer keeper reads an
// older folder field by field.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace hand::keep::disk {

inline constexpr std::uint32_t kMagic = 0x44504b48u;   // "HKPD"
inline constexpr std::uint32_t kFormat = 2;            ///< 2: a file ends in its length and checksum (seal)
inline constexpr std::uint32_t kEnd = 0x45504b48u;     // "HKPE"
inline constexpr std::size_t kEndSize = 4 + 8 + 8;     ///< kEnd, the length before it, that much's FNV-1a 64

struct Tab {
    std::uint32_t magic = kMagic, format = kFormat;
    std::uint64_t id = 0;
    std::uint16_t cols = 80, rows = 24;
    std::string title, cwd, program, place;
    std::string pack;            ///< the screen and history at the checkpoint (a toe pack)
    std::string tail;            ///< the output after it
    std::uint64_t upstream = 0;  ///< a relayed tab: its place's offset just past `tail`
    std::uint64_t saved = 0;     ///< unix seconds
    std::vector<std::string> argv;                              ///< what started it (run again only if it is a shell or a login)
    std::vector<std::pair<std::string, std::string>> env;       ///< what the window asked for it
    auto fields(this auto& s) {
        return std::tie(s.magic, s.format, s.id, s.cols, s.rows, s.title, s.cwd, s.program, s.place, s.pack, s.tail, s.upstream, s.saved,
                        s.argv, s.env);
    }
};

struct Layout {
    std::string who, data;
    auto fields(this auto& s) { return std::tie(s.who, s.data); }
};

struct Index {
    std::uint32_t magic = kMagic, format = kFormat;
    std::string instance;              ///< the run that wrote it
    std::uint64_t next_tab = 1;
    std::vector<std::uint64_t> tabs;   ///< in order
    std::vector<Layout> layouts;
    std::string relay;                 ///< the places (Relay::save_cold)
    std::uint64_t saved = 0;
    auto fields(this auto& s) { return std::tie(s.magic, s.format, s.instance, s.next_tab, s.tabs, s.layouts, s.relay, s.saved); }
};

/// Where the keeper at `address` keeps its tabs: the user's state folder
/// (it outlives a reboot, unlike the runtime folder the socket is in) for
/// this user's own keeper (and `keep-next`); "" for any other address. A
/// session with a runtime folder of its own (nested, a test's) has its own.
[[nodiscard]] std::string folder_for(const std::string& address, const std::string& default_address);

/// What says a file is whole, after its last field: kEnd, the length of what
/// is before it and its checksum (little-endian, as THP's fields are). The
/// rename keeps a power cut from leaving half a file; this catches what it
/// cannot: a disk that lost or changed bytes, a copy cut short. An upgrade's
/// state (keep.cpp) ends the same way.
void seal(std::string& bytes);
enum class End : std::uint8_t {
    none,      ///< it does not end in one: written before there was one, or cut short
    damaged,   ///< it does, and the bytes before it are not the ones it was made for
    whole,
};
[[nodiscard]] End end_of(std::string_view bytes);

/// As `format` says: 1 (what older keepers wrote) has no end.
[[nodiscard]] std::string encode(const Index& i);
[[nodiscard]] std::string encode(const Tab& t);
bool write(const std::string& folder, const Index& i);
bool write(const std::string& folder, const Tab& t);
/// A write in its two halves. stage(): the bytes in a new file beside the
/// one they are for -- written, not yet on disk for good, not yet in its
/// place. commit(): that file synced, then renamed over the old one (or, if
/// it cannot be, removed). write() is one after the other. They are apart for
/// a keeper's child (keep.cpp, disk_fork): the first half is its work, and
/// for the second -- the wait for the disk -- it becomes `hand keep --sync`,
/// a process that shares no memory with the keeper any more.
struct Staged {
    std::string tmp, dst;   ///< "" and "": it could not be written
    explicit operator bool() const noexcept { return !tmp.empty(); }
};
[[nodiscard]] Staged stage(const std::string& folder, const Index& i);
[[nodiscard]] Staged stage(const std::string& folder, const Tab& t);
bool commit(const std::string& tmp, const std::string& dst);
void erase(const std::string& folder, std::uint64_t id);
/// Every tab file the index does not name (tabs that ended since).
void prune(const std::string& folder, const std::vector<std::uint64_t>& keep);
/// Everything: the keeper ended with no tabs (or the user quit).
void clear(const std::string& folder);

[[nodiscard]] std::optional<Index> read_index(const std::string& folder);
[[nodiscard]] std::optional<Tab> read_tab(const std::string& folder, std::uint64_t id);

}  // namespace hand::keep::disk

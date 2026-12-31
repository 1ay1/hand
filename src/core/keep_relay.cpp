// hand::keep::Relay -- places: other hosts' tabs as this keeper's own
// (src/core/keep_relay.hpp says how; THP §11 says why).

#include "keep_relay.hpp"

#include <hand/core/keep.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>
#include <hand/core/pty.hpp>

#include <mayag/core/os.hpp>
#include <mayag/core/target.hpp>

#include <toe/term/pack.hpp>
#include <toe/term/snapshot.hpp>
#include <toe/term/update.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <concepts>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>

#if !MAYAG_OS_WINDOWS
#  include <csignal>
#  include <fcntl.h>
#  include <sys/socket.h>
#  include <unistd.h>
extern char** environ;
#endif

namespace hand::keep {

namespace {

namespace thp = toe::thp;
using Clock = Relay::Clock;
using TabId = thp::TabId;
using namespace std::chrono_literals;

constexpr std::size_t kMaxPlaces = 32;
// What a place's keeper may make this one hold: it is another machine's program, and
// may be an older hand, a broken one, or not hand at all.
constexpr std::size_t kMaxPlaceTabs = 128;           ///< its tabs relayed here (each is a socket pair and a ring)
constexpr std::size_t kMaxTitle = 256, kMaxCwd = 4096, kMaxProgram = 64;
constexpr std::size_t kMaxUnsent = 16u << 20;        ///< what waits to go to it: past that it is not reading, and is dropped
constexpr std::size_t kMaxOpens = 64;                ///< opens asked of it and not answered
constexpr auto kOpenWait = 30s;                      ///< ...one not answered by then: its window hears no
constexpr auto kHelloWait = 120s;                    ///< reached, and no hello by then (ssh asking the user aside): not a keeper
// What we let dev send unacked, per tab. All of it can be in the one stream every
// tab of the place shares -- in ssh's window, in a send buffer, on the wire -- in
// front of another tab's echo, and on a link the flood fills that is time: at
// 100 Mbit/s (a wired LAN that is not gigabit: measured, 11.5 MB/s) the 4 MB this
// was put every key in every other tab of the place a third of a second behind a
// flood, and a spinner there into three bursts a second. 128 KB is 11 ms of that
// link; a 100 ms link still carries 1.3 MB/s of one tab's output, and what a
// flood outruns is skipped ahead of anyway (§7).
//
// ...which is all a far link then carries of a tab, whatever the link: 128 KB a
// round trip, 640 KB/s at 200 ms -- a tab that prints 1.2 MB/s over a link of
// 8 MB/s was 2.6 s behind after 2.5. A keeper that measures the link (0.6.3 on)
// has on its way what the link carries in the trip and a moment, by itself: to
// such a one the window is kPacedWindow (keep_wire.hpp, x-hand-window), which
// an older keeper does not read.
constexpr std::uint64_t kWindow = 128u << 10;
constexpr std::uint64_t kPacedWindow = 8u << 20;     ///< (twice what such a keeper ever has on a link's way: never what holds it)
constexpr std::uint64_t kAckEvery = kWindow / 4;     ///< acks only keep dev's window open: rarely
constexpr std::size_t kQueueCap = kPacedWindow + (1u << 20);   ///< a tab's output not yet in its socket (dev respects the window)
constexpr std::size_t kMaxSnap = 256u << 20;         ///< a screen in parts: all of them at most
constexpr std::size_t kErrTail = 2048;               ///< what we keep of the command's stderr
constexpr std::size_t kInputChunk = 64u << 10;
constexpr auto kFirstRetry = 250ms;
constexpr auto kBackoffMin = 1s;
constexpr auto kBackoffMax = 30s;
constexpr auto kKillGrace = 3s;
constexpr auto kQuiet = 5s;       ///< THP §7.1: a link quiet this long is pinged...
constexpr auto kDead = 15s;       ///< ...and one that brings nothing this long is dead
constexpr auto kFreshKeys = 1s;   ///< THP §5.2: keys lost in flight younger than this are sent again
constexpr auto kKeyBurst = 20ms;  ///< ...and keys typed within this of each other are kept as one
constexpr std::size_t kMaxRecent = 2u << 20;   ///< ...the newest of a tab's keys, at most: a link has no more of them on their way
constexpr std::size_t kMaxPeeksOut = 16;   ///< looks asked of a place and not answered yet
constexpr auto kPeekWait = 5s;             ///< ...one not answered by then is given up on
constexpr std::size_t kMaxPeekData = 1u << 20;
constexpr std::string_view kVt = "vt";
constexpr std::string_view kReset = "\x1b" "c" "\x1b[3J";   ///< before a mid-stream snapshot: RIS, then the history too
constexpr std::string_view kFrame = "\x1b[?2026h", kFrameEnd = "\x1b[?2026l";   ///< ...which is shown when all of it is there, not as it goes by
constexpr std::uint16_t kMaxSnapCols = 2000, kMaxSnapRows = 1000;   ///< a snapshot's size we will rewrap from
// A second link to a place, for the tabs that print most. One link is one TCP
// stream: a packet lost in it holds back every tab's bytes behind it until it
// is sent again, and on a network that loses some (Wi-Fi) a tab drawing 60
// frames a second beside another tab's flood stood still for 40 to 280 ms now
// and then, whatever the keepers did about what was on its way. So a tab that
// floods while another tab of its place is shown goes by a link of its own --
// the place's command run once more, asking nobody anything -- and comes back
// when it has gone quiet.
constexpr std::size_t kLoud = 256u << 10;   ///< a tab that brings this much in kLoudSpan floods...
constexpr auto kLoudSpan = 500ms;
constexpr auto kCalm = 3s;                  ///< ...until it has not for this long
constexpr auto kSecondIdle = 60s;           ///< the second link with no tab on it for this long is closed
constexpr auto kSecondAgain = 30s;          ///< one that dropped is not made again before
constexpr auto kSecondLater = 10min;        ///< ...and one that never came up (ssh would have to ask the user: it does not), not before this
constexpr int kSecondTries = 2;             ///< ...and after this many, not on this first link at all
constexpr auto kSecondHello = 30s;          ///< its hello is due by then (it asks nobody: nothing to wait for)
constexpr auto kStay = 60s;                 ///< a tab whose move was called off stays where it is this long
constexpr auto kHoldMost = 10s;             ///< keys held for a tab changing links go by then, on whichever link has it
constexpr std::size_t kMaxHeld = 64u << 10; ///< keys typed while a tab changes links: past that no more are read until they go

/// dev's `vt` snapshot, made at `from`, for a window that is `to`: a `vt`
/// snapshot means what it says only at the size it was made at (its screen is
/// painted cell for cell), so it is read at that size, rewrapped as a resize
/// rewraps, and written again. Unreadable: as it came.
std::string fit(const std::string& vt, toe::Extent from, toe::Extent to) {
    try {
        toe::term::Model m{toe::term::Config{}, from};
        (void)toe::term::feed_output(m, vt);
        toe::term::resize(m, to);
        return toe::term::vt_snapshot(m);
    } catch (const std::exception&) {
        return vt;
    }
}

#if !MAYAG_OS_WINDOWS
/// Two ends of a stream, ours nonblocking and `theirs` plain, as a program
/// expects its stdin and stdout. Both close-on-exec.
mayag::os::result<std::pair<mayag::os::local_stream, mayag::os::local_stream>> stream_for_child() {
    auto p = mayag::os::local_stream::pair();
    if (p) {
        const int theirs = p->second.handle().get();
        (void)::fcntl(theirs, F_SETFL, ::fcntl(theirs, F_GETFL) & ~O_NONBLOCK);
    }
    return p;
}
#endif

enum class Tag : std::uint8_t { link_in, link_out, err_in, tab_in, tab_out, second_in, second_out, second_err };
std::uint64_t tag(Tag t, std::size_t place, std::size_t tab = 0) {
    return (static_cast<std::uint64_t>(t) << 56) | (static_cast<std::uint64_t>(place & 0xffffff) << 32) | (tab & 0xffffffffu);
}

std::string last_line(std::string_view s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.remove_suffix(1);
    const auto nl = s.find_last_of("\r\n");
    if (nl != std::string_view::npos) s.remove_prefix(nl + 1);
    return std::string{s.substr(0, 300)};
}

void close_fd(int& fd) {
#if !MAYAG_OS_WINDOWS
    if (fd >= 0) ::close(fd);
#endif
    fd = -1;
}

/// Bytes waiting for a socket, taken from the front as it takes them. What was
/// taken stays in place until it is half of the string, then goes in one move:
/// erased at every write, megabytes behind a slow reader moved once per 64 KB
/// the socket took.
class Queue {
  public:
    Queue() = default;
    explicit Queue(std::string s) : s_(std::move(s)) {}
    [[nodiscard]] std::size_t size() const noexcept { return s_.size() - at_; }
    [[nodiscard]] bool empty() const noexcept { return at_ == s_.size(); }
    [[nodiscard]] const char* data() const noexcept { return s_.data() + at_; }
    [[nodiscard]] std::string str() const { return s_.substr(at_); }
    Queue& operator+=(std::string_view more) {
        s_.append(more);
        return *this;
    }
    void clear() noexcept {
        s_.clear();
        at_ = 0;
    }
    void take(std::size_t n) {
        at_ += std::min(n, size());
        if (at_ == s_.size()) clear();
        else if (at_ >= (64u << 10) && at_ * 2 >= s_.size()) {
            s_.erase(0, at_);
            at_ = 0;
        }
    }

  private:
    std::string s_;
    std::size_t at_ = 0;
};

/// One of a place's tabs: its remote id, our end of its socket, and where
/// dev's stream stands.
struct RTab {
    TabId local{};
    std::uint64_t remote = 0;
    int k = -1;                    ///< our end of the tab's socket (the keeper holds the other)
    Queue kq;                      ///< dev's output not yet taken by the socket
    std::uint64_t rat = 0;         ///< dev's offset of the next byte we get: `have` on reattach
    std::uint64_t acked = 0;       ///< the last ack sent
    bool attached = false;         ///< on this link
    /// Ours to show: opened through us, or wanted here (a window showed it,
    /// typed into it) -- until another machine's window takes it. Only such
    /// a tab is shown again by itself when the link comes back; one dev
    /// lists from elsewhere is listed here, not taken.
    bool mine = false;
    bool far_shown = false;        ///< another window there shows it (another machine's): not free here either
    std::string far_by;            ///< ...on which computer, as dev's `lent` names it ("": a window of dev's own, or not said)
    bool fresh = true;             ///< nothing written yet: a first snapshot needs no reset
    bool ended = false;            ///< dev said so: close k once kq is out
    bool shut = false;             ///< the keeper closed its end: nothing more to read
    bool anew = false;             ///< attach with no `have`: dev restarted and restored it (THP §6.1)
    /// Another window had it since we did: what dev printed meanwhile was drawn
    /// for that window's size. A dev that knows (ext::kSizedCap) answers our
    /// `have` with a snapshot when it must; an older one is asked for one.
    bool lost = false;
    /// dev's last snapshot was the screen alone (it skipped us ahead, ext part):
    /// the whole follows once we have caught up -- or is asked for, if the link
    /// drops before then.
    bool thin = false;
    bool opening = false;          ///< asked for, and nothing of it here yet: its screen comes ahead of the whole (kFirstCap), and that is no flood
    std::string parts;             ///< the next snapshot's data so far (ext part)
    bool parts_thin = false;
    /// A snapshot is in kq: acked (its `at`) once the socket has all of it. dev
    /// may not skip ahead again before (THP §7), and nothing may ever follow a
    /// screen the tab has run past: with no ack for it, the tab stood still.
    bool snap_ack = false;
    // ── which of the place's links shows it (Second) ──
    int lane = 0;                  ///< 0: the first; 1: the second
    /// Changing links: the other one was asked for it (`attach`, from `join`), and
    /// what that link brings of it waits in `ahead` until this one says `taken` --
    /// dev's keeper gave it to the other, and this link's stream of it is whole.
    int to = -1;
    std::uint64_t join = 0;        ///< where the other link's stream of it starts (kNothing: with a screen)
    std::vector<ext::Down> ahead;
    std::size_t ahead_n = 0;       ///< ...its bytes
    std::uint64_t skip = 0;        ///< the new link's next bytes that the old one brought already
    /// Its keys wait (`held`) from the ask until the new link's `took`: sent on
    /// the old link meanwhile they may arrive after dev's keeper gave the tab to
    /// the new one, and be dropped there.
    bool hold = false;
    std::string held;
    Clock::time_point hold_at{};      ///< ...since then
    Clock::time_point ours_until{};   ///< a `taken` on its link before then is from a move called off: asked for again, not another machine's
    Clock::time_point stay_until{};   ///< not moved before
    /// After an upgrade in place, for a tab the last image had on its second
    /// link or was moving: what the first link still brings of it was asked for
    /// by that image, from another offset -- not heard until this ping of ours
    /// is answered (the attach that follows it is this image's).
    std::uint64_t deaf = 0;
    std::uint64_t span_n = 0;         ///< the output it brought in the span now counted...
    Clock::time_point span_at{};      ///< ...which began then
    Clock::time_point loud_at{};      ///< when it last flooded (kLoud in a span, or dev skipped it ahead)
    // THP §5.2: our keys in dev's count (from its `took`), and the ones sent lately
    bool counted = false;          ///< `sent` is in dev's count
    std::uint64_t sent = 0;
    std::uint64_t at_attach = 0;   ///< `sent` as we last attached: what dev's `took` answers
    struct Key {
        std::uint64_t at = 0;
        std::string bytes;
        Clock::time_point when{};
    };
    std::vector<Key> recent;
    std::int32_t code = -1;
    std::uint16_t cols = 80, rows = 24;
    std::uint16_t px_w = 0, px_h = 0;   ///< the grid's pixels, as the window here last said (0: not said)
    std::uint16_t look_cols = 0, look_rows = 0;   ///< the size of the last screen of it passed on to a look here (0: none yet)
    std::string title, cwd, program;
    [[nodiscard]] std::uint64_t written() const noexcept { return rat > kq.size() ? rat - kq.size() : 0; }
    /// dev's output (not its screens) that this end has and the tab's socket does not.
    [[nodiscard]] std::uint64_t unread() const noexcept { return rat - std::min(rat, std::max(written(), acked)); }
    /// Off whatever link it was on (the link went, another window took it): the first again, when it is shown again.
    void loose() {
        attached = false;
        lane = 0;
        to = -1;
        ahead.clear();
        ahead_n = 0;
        skip = 0;
        hold = false;
        held.clear();
        deaf = 0;
        parts.clear();   // a screen half here: the next link brings it again
        parts_thin = false;
    }
};

/// A name from another machine, as this keeper will list it: no control bytes
/// (it is drawn in a window, and printed by --status), cut at a character.
std::string tidy(std::string_view s, std::size_t cap) {
    std::string out;
    out.reserve(std::min(s.size(), cap));
    for (const char ch : s) {
        const auto u = static_cast<unsigned char>(ch);
        if (out.size() >= cap) break;
        if (u < 0x20 || u == 0x7f) continue;
        out.push_back(ch);
    }
    // not mid-character: back over the bytes of one cut short
    std::size_t tail = 0;
    while (tail < out.size() && tail < 4 && (static_cast<unsigned char>(out[out.size() - 1 - tail]) & 0xC0) == 0x80) ++tail;
    if (tail < out.size()) {
        const auto lead = static_cast<unsigned char>(out[out.size() - 1 - tail]);
        const std::size_t want = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
        if (want != tail) out.resize(out.size() - tail - (lead >= 0xC0 ? 1 : 0));
    }
    return out;
}
toe::thp::TabInfo tidy(toe::thp::TabInfo i) {
    i.title = tidy(i.title, kMaxTitle);
    i.cwd = tidy(i.cwd, kMaxCwd);
    i.program = tidy(i.program, kMaxProgram);
    return i;
}

/// A place's second link (kLoud): the same command, run again.
struct Second {
    std::int64_t pid = -1;
    ipc::Conn conn;
    int err = -1;
    std::string errtail;
    thp::Decoder<ext::Down> in;
    bool greeted = false;
    bool pings = false;
    bool ping_out = false;
    std::uint64_t ping_id = 0;
    std::string gen;
    Clock::time_point heard{}, hello_by{};
    Clock::time_point idle_since{};   ///< since when no tab is on it
    Clock::time_point again_at{};     ///< not made again before
    bool cannot = false;              ///< it cannot be (the command does not start, another keeper answers it, it never came up kSecondTries times): not tried again on this link
    int fails = 0;                    ///< times it never came up, on this first link
};

struct Place {
    std::string name;
    std::vector<std::string> argv;
    ext::PlaceInfo::State state = ext::PlaceInfo::State::connecting;
    std::string detail, who, instance;
#if !MAYAG_OS_WINDOWS
    pid_t pid = -1;
#endif
    ipc::Conn conn;
    int err = -1;
    std::string errtail;
    thp::Decoder<ext::Down> in;
    bool greeted = false;
    Second second;
    bool ever_up = false;
    bool reborn = false;           ///< its hello named a new instance: its `tabs` say which of ours it restored
    // THP §7.1
    bool pings = false;            ///< it answers ping
    bool yields = false;           ///< it can be asked for a tab a window there has (ext::kYieldCap)
    bool names = false;            ///< it takes a tab's title from here (ext::kTitleCap); not carried over an upgrade: its next hello says
    bool peeks = false;            ///< it answers a look at a tab (ext::kPeekCap); as `names`
    bool sizes = false;            ///< it never resumes a tab across a size change (ext::kSizedCap); as `names`
    /// A look asked of dev and not answered yet: ONE per tab, for every asker here. dev
    /// knows this keeper as one link, and a link's next look at a tab takes the place of
    /// the one it held -- two windows here (or the page's preview and its rows' glances)
    /// asking each for itself would undo each other's.
    struct PeekAsk { std::uint64_t link = 0; std::uint32_t req = 0; std::uint64_t have = 0; bool wait = false; };
    struct PeekOut {
        std::uint64_t local = 0;   ///< the tab, by this keeper's id
        std::uint64_t have = 0;    ///< what dev was asked about
        bool wait = false;
        Clock::time_point when{};
        std::vector<PeekAsk> asks;
    };
    std::map<std::uint32_t, PeekOut> peeks_out;   ///< by the req we sent dev (not carried over an upgrade: the window asks again)
    std::uint32_t next_peek = 1;
    std::string gen;               ///< its keeper's generation, as its last hello said: another one is a new binary there
    bool ping_out = false;
    std::uint64_t ping_id = 0;
    Clock::time_point heard{}, ping_sent{};
    std::uint32_t rtt_ms = 0;
    std::uint32_t lost = 0;        ///< key bytes that never arrived at the last reconnect
    int tries = 0;
    std::uint64_t run = 0;         ///< how many times its command was started (not carried over an upgrade)
    Clock::time_point retry_at{};
    std::vector<RTab> tabs;
    struct Pending { std::uint64_t link = 0; std::uint32_t req = 0; Clock::time_point when{}; };
    std::map<std::uint32_t, Pending> opens;   ///< by the req we sent dev
    Clock::time_point hello_by{};             ///< reached: its hello is due by then (extended while ssh asks the user)
    bool refused_tabs = false;                ///< it lists more tabs than are relayed (said once)
    std::uint64_t refused_tab = 0;            ///< the tab last asked for there and not had (ours), why in its keeper's words, and how many so far
    std::string refused;
    std::uint32_t refusals = 0;
    std::uint32_t next_req = 1;
    std::vector<std::uint64_t> ends;          ///< tabs ended here, until dev lists them no more (the link may die with the word on its way)

    [[nodiscard]] bool up() const noexcept { return state == ext::PlaceInfo::State::up; }
    RTab* remote(std::uint64_t id) {
        for (RTab& t : tabs)
            if (t.remote == id) return &t;
        return nullptr;
    }
    template <thp::Message M>
    void send(const M& m, int lane = 0) {
        if (ipc::Conn& c = lane != 0 ? second.conn : conn; c.ok()) (void)c.send(thp::encode(m));
    }
};

/// A command of ours that is leaving: its stdin closed (ssh delivers what
/// was queued and goes), SIGTERM after a moment, SIGKILL after a grace.
struct Leaving {
#if !MAYAG_OS_WINDOWS
    pid_t pid = -1;
#endif
    Clock::time_point since{};
    int stage = 0;   ///< 0: told by EOF, 1: SIGTERM sent, 2: SIGKILL sent
};
constexpr auto kLeaveEof = 1s;

// ── the state an upgrade carries (THP's codec, like keep.cpp's) ─────────────

struct SavedRTab {
    std::uint64_t local = 0, remote = 0;
    std::int64_t k = -1;
    std::string kq;
    std::uint64_t rat = 0, acked = 0;
    std::uint8_t fresh = 1, ended = 0;
    std::int32_t code = -1;
    std::uint16_t cols = 80, rows = 24;
    std::string title, cwd, program;
    std::uint8_t counted = 0, mine = 0;
    std::uint64_t sent = 0;
    std::uint8_t attached = 2, far_shown = 0;   ///< 2: from a keeper that did not say
    std::string far_by;
    std::uint8_t thin = 0, parts_thin = 0, snap_ack = 0;
    std::string parts;
    std::uint8_t again = 0;   ///< it was on the place's second link, which does not carry over: asked of the first by the next image
    std::uint64_t keys_at = 0;   ///< ...and its keys sent lately (they may have gone with that link), and those held for it
    std::string keys, held;
    auto fields(this auto& s) {
        return std::tie(s.local, s.remote, s.k, s.kq, s.rat, s.acked, s.fresh, s.ended, s.code, s.cols, s.rows, s.title, s.cwd, s.program,
                        s.counted, s.mine, s.sent, s.attached, s.far_shown, s.far_by, s.thin, s.parts_thin, s.snap_ack, s.parts, s.again,
                        s.keys_at, s.keys, s.held);
    }
};
struct SavedPlace {
    std::string name;
    std::vector<std::string> argv;
    std::uint8_t state = 0;
    std::string detail, who, instance;
    std::int32_t pid = -1;
    std::int64_t fd = -1, err = -1;
    std::string unsent, pending, errtail;
    std::uint8_t greeted = 0, ever_up = 0;
    std::int32_t tries = 0;
    std::int64_t retry_ms = 0;   ///< from now
    std::vector<SavedRTab> tabs;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> opens;   ///< req -> (link << 32 | their req)
    std::uint32_t next_req = 1;
    std::vector<std::uint64_t> ends;
    std::uint8_t pings = 0;
    std::uint32_t rtt_ms = 0, lost = 0;
    std::uint8_t yields = 0;
    std::string gen;
    auto fields(this auto& s) {
        return std::tie(s.name, s.argv, s.state, s.detail, s.who, s.instance, s.pid, s.fd, s.err, s.unsent, s.pending, s.errtail,
                        s.greeted, s.ever_up, s.tries, s.retry_ms, s.tabs, s.opens, s.next_req, s.ends, s.pings, s.rtt_ms, s.lost, s.yields, s.gen);
    }
};
struct SavedRelay {
    std::uint32_t format = 1;
    std::vector<SavedPlace> places;
    std::vector<std::int32_t> leaving;
    auto fields(this auto& s) { return std::tie(s.format, s.places, s.leaving); }
};

std::optional<SavedRelay> read_saved(std::string_view blob, std::string* why) {
    SavedRelay s;
    if (blob.empty()) return s;
    thp::wire::Reader r{blob};
    r.get_fields(s);
    if (!r.ok() || s.format != 1) {
        if (why != nullptr) *why = "the relay's state is not one this binary reads";
        return std::nullopt;
    }
    return s;
}

}  // namespace

// ═════════════════════════════════════════════════════════════════════════════

struct Relay::Impl {
    Host& host;
    std::string address, exe;
    std::vector<Place> places;
    std::vector<Leaving> leaving;
    std::string scratch;
    bool seconds = true;   ///< places get a second link when a tab floods beside another (kLoud)
    int from = 0;          ///< the link whose message is being served (0: a place's first, 1: its second)

    Impl(Host& h, std::string a, std::string e) : host(h), address(std::move(a)), exe(std::move(e)) {}

    ~Impl() {
        for (Place& p : places) {
            p.peeks_out.clear();   // (nobody to tell: the keeper is going)
            stop(p);
            for (RTab& t : p.tabs) close_fd(t.k);
        }
#if !MAYAG_OS_WINDOWS
        for (const Leaving& l : leaving)
            if (l.pid > 0) (void)mayag::os::end_child(static_cast<std::uint64_t>(l.pid));
#endif
    }

    void note(const std::string& s) { host.relay_note(s); }

    /// What this keeper says of itself to a place's: this computer's name
    /// (so dev can say who asks for a tab and who shows it), and what it
    /// reads. Said again after an upgrade in place: it is this binary's.
    [[nodiscard]] static thp::Hello hello() {
        return thp::Hello{.who = "hand", .place = proc::host_name().substr(0, 64),
                          .caps = {"window=" + std::to_string(kWindow), std::string{ext::kPacedWindowCap} + "=" + std::to_string(kPacedWindow), "snap=vt", "ping",
                                   std::string{ext::kLentCap}, std::string{ext::kPartsCap}, std::string{ext::kFirstCap}}};
    }

    Place* place(std::string_view name) {
        for (Place& p : places)
            if (p.name == name) return &p;
        return nullptr;
    }
    std::pair<Place*, RTab*> find(TabId local) {
        for (Place& p : places)
            for (RTab& t : p.tabs)
                if (t.local == local) return {&p, &t};
        return {nullptr, nullptr};
    }

    // ── the command ────────────────────────────────────────────────────────

    /// A command of a place's, run: our end of its link, its stderr, or why not.
    struct Child {
        std::int64_t pid = -1;
        int fd = -1, err = -1;
        std::string why;
    };
    /// Run `args` for place `name`: its stdin and stdout one end of a socket
    /// pair (the link), its stderr another's (what it says when it fails), no
    /// controlling tty -- ssh asks through askpass instead, which asks the
    /// user, or (`quiet`) only what the keeper was given before.
    Child spawn(const std::string& name, std::vector<std::string> args, bool quiet) {
        Child c;
#if MAYAG_OS_WINDOWS
        (void)name;
        (void)args;
        (void)quiet;
        c.why = "places are not on Windows yet";
        return c;
#else
        if (args.empty()) {
            c.why = "no way to reach it is known";
            return c;
        }
        const std::string path = plat::find_program(args.front());
        if (path.empty()) {
            c.why = args.front() + " is not installed";
            return c;
        }
        auto link = stream_for_child(), said = stream_for_child();
        if (!link || !said) {
            c.why = std::string{"no socket: "} + std::strerror((link ? said : link).error().native);
            return c;
        }
        mayag::os::process_spec spec;
        spec.argv = std::move(args);
        spec.argv.front() = path;
        spec.new_session = true;   // no controlling tty: ssh asks through askpass
        spec.env_is_complete = true;
        for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
            const std::string_view kv{*e};
            if (kv.starts_with("SSH_ASKPASS=") || kv.starts_with("SSH_ASKPASS_REQUIRE=") || kv.starts_with("HAND_ASKPASS")) continue;
            if (const auto eq = kv.find('='); eq != std::string_view::npos) spec.env.emplace_back(kv.substr(0, eq), kv.substr(eq + 1));
        }
        spec.env.emplace_back("SSH_ASKPASS", exe);
        spec.env.emplace_back("SSH_ASKPASS_REQUIRE", "force");
        spec.env.emplace_back("HAND_ASKPASS", address);
        spec.env.emplace_back("HAND_ASKPASS_PLACE", name);
        if (quiet) spec.env.emplace_back("HAND_ASKPASS_QUIET", "1");
        const auto theirs = link->second.handle().get();
        // (known by its id: it goes on through an upgrade of this keeper)
        const auto id = mayag::os::start_child(spec, {.in = theirs, .out = theirs, .err = said->second.handle().get()});
        if (!id) {
            c.why = std::string{"could not start it: "} + std::strerror(id.error().native);
            return c;
        }
        c.pid = static_cast<std::int64_t>(*id);
        c.fd = link->first.release();
        c.err = said->first.release();
        return c;
#endif
    }

    /// Run the place's command: the link to it.
    bool start(Place& p) {
        stop(p);
        p.in = {};
        p.greeted = false;
        p.reborn = false;
        p.pings = false;
        p.ping_out = false;
        p.heard = Clock::now();
        p.errtail.clear();
        p.state = ext::PlaceInfo::State::connecting;
        p.detail = "connecting";
        p.second.cannot = false;   // another link, maybe another network: tried again
        p.second.again_at = {};
        p.second.fails = 0;
        for (RTab& t : p.tabs) t.attached = false;
        const Child c = spawn(p.name, p.argv, false);
        if (c.pid < 0) {
            p.state = ext::PlaceInfo::State::failed;
            p.detail = c.why;
            return false;
        }
#if !MAYAG_OS_WINDOWS
        p.pid = static_cast<pid_t>(c.pid);
#endif
        ++p.run;
        p.conn = ipc::Conn::resume(c.fd, {});
        p.err = c.err;
        p.hello_by = Clock::now() + kHelloWait;
        p.send(hello());
        note("place " + p.name + ": reaching it (" + p.argv.front() + ", pid " + std::to_string(c.pid) + ")");
        return true;
    }

    // ── the second link (kLoud) ────────────────────────────────────────────

    /// The place's command once more. ssh: a connection of its own (one shared
    /// with the first is the first's stream again), that asks the user nothing
    /// -- what the first was let in with (a key, an agent, a password the
    /// keeper still has) lets this one in, or it is not made.
    void second_start(Place& p) {
        Second& b = p.second;
        second_stop(p);
        std::vector<std::string> args = p.argv;
        if (!args.empty() && std::filesystem::path{args.front()}.filename() == "ssh")
            args.insert(args.begin() + 1, {"-o", "ControlMaster=no", "-o", "ControlPath=none", "-o", "NumberOfPasswordPrompts=1"});
        const Child c = spawn(p.name, std::move(args), true);
        const auto now = Clock::now();
        if (c.pid < 0) {
            b.cannot = true;
            note("place " + p.name + ": no second link (" + c.why + ")");
            return;
        }
        b.pid = c.pid;
        b.conn = ipc::Conn::resume(c.fd, {});
        b.err = c.err;
        b.heard = now;
        b.hello_by = now + kSecondHello;
        p.send(hello(), 1);
    }

    /// Close it (if any). Its tabs are on no link.
    void second_stop(Place& p) {
        Second& b = p.second;
        b.conn = {};
        close_fd(b.err);
        b.in = {};
        b.errtail.clear();
        b.greeted = false;
        b.ping_out = false;
#if !MAYAG_OS_WINDOWS
        if (b.pid > 0) leaving.push_back(Leaving{.pid = static_cast<pid_t>(b.pid), .since = Clock::now()});
#endif
        b.pid = -1;
        for (RTab& t : p.tabs) {
            if (t.to == 1) call_off(p, t, true);   // dev's keeper may have given it to that link already
            if (t.lane == 1 && t.to != 0) t.loose();
        }
    }

    /// It dropped, or never came up: its tabs go on by the first link, from
    /// where each stands.
    void second_drop(Place& p, const std::string& why) {
        Second& b = p.second;
        if (!b.conn.ok() && b.pid < 0) return;
        const bool was = b.greeted;
        second_err(p);
        const std::string said = last_line(b.errtail);
        std::vector<std::pair<std::uint64_t, std::string>> back;   // (and the keys each was holding: off a link, a tab lets them go)
        for (RTab& t : p.tabs)
            if (t.lane == 1 && !t.ended) back.emplace_back(t.remote, t.to == 0 ? std::string{} : std::exchange(t.held, {}));
        second_stop(p);
        const auto now = Clock::now();
        if (was) b.again_at = now + kSecondAgain;
        else if (++b.fails >= kSecondTries) b.cannot = true;   // (each try that ssh refuses is a failed login in that machine's log)
        else b.again_at = now + kSecondLater;
        note("place " + p.name + (was ? ": its second link dropped (" : ": no second link (") + (said.empty() ? why : said) + ")");
        if (!p.up()) return;
        for (auto& [id, held] : back) {
            RTab* t = p.remote(id);
            if (t == nullptr) continue;
            // (on its way to the first already: what that link has brought of it is its stream now)
            if (t->to == 0) {
                join(p, *t);
            } else {
                attach(p, *t);
                if (!t->attached) continue;
                keep_keys(*t);   // keys on their way went with the link: its `took` says which, before more are typed after them
                t->held = std::move(held);
            }
        }
    }

    void second_err(Place& p) { drain_err(p.second.err, p.second.errtail); }

    /// Stop the command (if any): the link is gone. Tabs stay.
    void stop(Place& p) {
        p.conn = {};
        close_fd(p.err);
        p.greeted = false;
        // looks on their way: their windows hear there will be no answer
        for (const auto& [id, o] : std::exchange(p.peeks_out, {}))
            for (const Place::PeekAsk& a : o.asks) host.relay_peeked(a.link, ext::Peeked{.req = a.req, .tab = o.local, .why = "its link is down"});
        second_stop(p);
        for (RTab& t : p.tabs) t.loose();
#if !MAYAG_OS_WINDOWS
        if (p.pid > 0) {
            // its link just closed: ssh sends what was queued, sees the EOF and
            // goes; one that does not is ended (tick)
            leaving.push_back(Leaving{.pid = p.pid, .since = Clock::now()});
            p.pid = -1;
        }
#endif
    }

    /// The link dropped (or never came up).
    void drop(Place& p, const std::string& why) {
        // (said while serving the second link: that one is what broke)
        if (from == 1) return second_drop(p, why);
        const bool was_up = p.up();
        // what the command said last explains it best ("Permission denied")
        drain_err(p);
        const std::string said = last_line(p.errtail);
        stop(p);
        for (auto& [req, w] : p.opens) host.relay_opened(w.link, w.req, TabId::none, p.name + ": the link dropped");
        p.opens.clear();
        if (p.ever_up) {
            p.state = ext::PlaceInfo::State::retrying;
            // the first try comes at once (a killed ssh, a blip: back in well
            // under a second), then 1, 2, 4 ... 30 s apart
            const auto wait = p.tries == 0 ? std::chrono::milliseconds{kFirstRetry}
                                           : std::min<std::chrono::milliseconds>(kBackoffMax, kBackoffMin * (1 << std::min(p.tries - 1, 5)));
            ++p.tries;
            p.retry_at = Clock::now() + wait;
            p.detail = (said.empty() ? why : said) + (wait < 1s ? std::string{" · trying again"} : " · again in " + std::to_string(wait.count() / 1000) + " s");
            if (was_up) note("place " + p.name + ": dropped (" + (said.empty() ? why : said) + ")");
        } else {
            p.state = ext::PlaceInfo::State::failed;
            p.detail = said.empty() ? why : said;
            note("place " + p.name + ": could not be reached (" + p.detail + ")");
        }
        host.relay_changed();
    }

    void drain_err(Place& p) { drain_err(p.err, p.errtail); }
    void drain_err(int& err, std::string& tail) {
#if !MAYAG_OS_WINDOWS
        if (err < 0) return;
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(err, buf, sizeof buf);
            if (n > 0) {
                tail.append(buf, static_cast<std::size_t>(n));
                if (tail.size() > kErrTail) tail.erase(0, tail.size() - kErrTail);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n == 0) close_fd(err);   // the command closed it (it is leaving)
            break;
        }
#else
        (void)err;
        (void)tail;
#endif
    }

    // ── dev's tabs here ────────────────────────────────────────────────────

    /// A socket pair for a tab of dev's, its other end given to the keeper.
    RTab* adopt(Place& p, const thp::TabInfo& said) {
#if MAYAG_OS_WINDOWS
        (void)p;
        (void)said;
        return nullptr;
#else
        if (p.tabs.size() >= kMaxPlaceTabs) {
            if (!std::exchange(p.refused_tabs, true))
                note("place " + p.name + ": it lists more than " + std::to_string(kMaxPlaceTabs) + " tabs: the rest are not relayed");
            return nullptr;
        }
        const thp::TabInfo i = tidy(said);
        auto pair = mayag::os::local_stream::pair();
        if (!pair) {
            note("place " + p.name + ": no socket for a tab: " + std::strerror(pair.error().native));
            return nullptr;
        }
        const TabId local = host.relay_add(p.name, i, pair->second.release());
        if (local == TabId::none) return nullptr;
        RTab t;
        t.local = local;
        t.remote = i.id;
        t.k = pair->first.release();
        t.cols = i.cols;
        t.rows = i.rows;
        t.title = i.title;
        t.cwd = i.cwd;
        t.program = i.program;
        p.tabs.push_back(std::move(t));
        return &p.tabs.back();
#endif
    }

    /// Show it on this link: resume from where we are, or a snapshot.
    void attach(Place& p, RTab& t) {
        if (t.attached || t.ended || !p.greeted) return;
        t.attached = true;
        t.lane = 0;
        t.mine = true;
        t.at_attach = t.sent;
        t.opening = true;
        // a window has it: only the user asking gets here (want, a key), so
        // that window is asked for it
        if (t.far_shown && p.yields) p.send(ext::Take{.tab = t.remote});
        // (thin: the screen we have is without its history, which dev owes us still)
        const bool whole = t.fresh || t.anew || t.thin || (t.lost && !p.sizes);
        p.send(thp::Attach{.tab = TabId{t.remote}, .cols = t.cols, .rows = t.rows, .have = whole ? thp::kNothing : t.rat,
                           .formats = {std::string{kVt}}});
    }

    /// Ask its other link for it. dev's keeper gives a tab to the link that
    /// asked last and says `taken` to the one that had it: until that comes
    /// this link's stream of it goes on (a tab that ends first has said all
    /// of its last output here), and what the other brings waits (hear).
    void move(Place& p, RTab& t, int to) {
        t.to = to;
        t.ahead.clear();
        t.ahead_n = 0;
        t.at_attach = t.sent;
        keep_keys(t);
        // (thin: the screen we have is without its history, which dev owes us still)
        t.join = t.fresh || t.anew || t.thin ? thp::kNothing : t.rat;
        p.send(thp::Attach{.tab = TabId{t.remote}, .cols = t.cols, .rows = t.rows, .have = t.join, .formats = {std::string{kVt}}}, to);
    }

    /// The link it was on has said the last of it (`taken`), or is gone: it
    /// is on the one that was asked, whose stream began at `join` -- what
    /// came by the old link since is here already, and skipped.
    void join(Place& p, RTab& t) {
        const int to = std::exchange(t.to, -1);
        if (to < 0) return;
        t.lane = to;
        t.parts.clear();   // a screen half here came by the old link: never finished
        t.parts_thin = false;
        t.skip = t.join == thp::kNothing ? 0 : t.rat - std::min(t.rat, t.join);
        // dev counts this link's window from where it was asked: so do we (what
        // the old link was acked for says nothing to this one)
        if (t.join != thp::kNothing) t.acked = std::min(t.acked, t.join);
        note("place " + p.name + ": tab " + std::to_string(t.remote) + (to == 1 ? " floods: it goes by the second link" : " is quiet: back on the first link"));
        const std::uint64_t id = t.remote;
        const int was = std::exchange(from, to);
        for (const ext::Down& m : std::exchange(t.ahead, {})) {
            RTab* now = p.remote(id);
            if (now == nullptr || now->lane != to || !now->attached) break;   // (what it said broke its link)
            std::visit([&](const auto& msg) { on(p, msg); }, m);
        }
        from = was;
        RTab* now = p.remote(id);
        if (now == nullptr) return;
        now->ahead_n = 0;
        if (now->attached && !now->ended && now->lane == to) push(p, *now);   // (its ack, if all it brought so far was here already)
        // the old link skipped it ahead while the new one was asked from where it
        // stood: its history is owed by a link that shows it no more -- asked for
        // again, all of it
        if (now->thin && now->join != thp::kNothing && now->attached && !now->ended && now->lane == to) {
            now->at_attach = now->sent;
            now->opening = true;
            p.send(thp::Attach{.tab = TabId{now->remote}, .cols = now->cols, .rows = now->rows, .have = thp::kNothing, .formats = {std::string{kVt}}}, to);
        }
    }

    /// The move is off: it stays on the link it is on. `maybe`: dev's keeper
    /// may have given it to the other link before that went -- a `taken`
    /// here soon is that, and no other machine's window.
    void call_off(Place& p, RTab& t, bool maybe) {
        t.to = -1;
        t.ahead.clear();
        t.ahead_n = 0;
        const auto now = Clock::now();
        t.stay_until = now + kStay;
        if (maybe) t.ours_until = now + kStay;
        release(p, t);
    }

    /// Its keys wait from now (it changes links, or the one it was on went).
    static void keep_keys(RTab& t) {
        t.hold = true;
        t.hold_at = Clock::now();
    }

    /// Its keys go again (held while it changed links).
    void release(Place& p, RTab& t) {
        if (!std::exchange(t.hold, false) || t.held.empty()) return;
        type(p, t, std::exchange(t.held, {}));
    }

    /// Keys for it, to dev.
    void type(Place& p, RTab& t, std::string keys) {
        if (t.counted) {   // THP §5.2: kept a moment, in case the link dies under them
            remember(t, keys, Clock::now());
            t.sent += keys.size();
        }
        p.send(thp::In{.tab = TabId{t.remote}, .data = {std::move(keys)}}, t.lane);
    }

    /// `keys`, typed now, among the tab's last. What is let go for room is the
    /// oldest: a `took` asks for the last keys sent, and a hole before them is
    /// as good as none of them kept. (It was the newest that were not kept, once
    /// there were 256: a tab typed into fast and in small pieces -- a paste, by
    /// a socket that takes a few KB at a time -- had its last keys here 0.85 s of
    /// every 2, and the rest of the time a link that died under them lost them.)
    static void remember(RTab& t, const std::string& keys, Clock::time_point now) {
        auto& r = t.recent;
        std::size_t gone = 0;
        while (gone < r.size() && now - r[gone].when > 2 * kFreshKeys) ++gone;
        std::size_t bytes = keys.size();
        for (std::size_t i = r.size(); i > gone; --i) {
            bytes += r[i - 1].bytes.size();
            if (bytes > kMaxRecent) {
                gone = i;
                break;
            }
        }
        r.erase(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(gone));
        constexpr std::size_t kRun = 64u << 10;   // (one entry, at most: what is sent again is cut from it)
        if (!r.empty() && r.back().at + r.back().bytes.size() == t.sent && now - r.back().when < kKeyBurst && r.back().bytes.size() + keys.size() <= kRun)
            r.back().bytes += keys;
        else
            r.push_back(RTab::Key{.at = t.sent, .bytes = keys, .when = now});
    }

    /// Dev's output into the tab's socket, as far as it takes it now.
    void push(Place& p, RTab& t) {
#if !MAYAG_OS_WINDOWS
        while (!t.kq.empty() && t.k >= 0) {
            const ssize_t n = ::send(t.k, t.kq.data(), t.kq.size(), MSG_NOSIGNAL);
            if (n > 0) {
                t.kq.take(static_cast<std::size_t>(n));
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            t.kq.clear();   // the keeper closed its end: nothing reads it any more
            break;
        }
#endif
        // keep dev's window open -- acks only as what it sent is truly taken (a screen
        // still queued is before the offset it stands for: nothing to ack yet). A
        // screen is acked the moment the socket has it all.
        if (t.attached && p.up() && (t.written() >= t.acked + kAckEvery || (t.snap_ack && t.written() >= t.acked))) {
            t.snap_ack = false;
            t.acked = t.written();
            p.send(thp::Ack{.tab = TabId{t.remote}, .upto = t.acked}, t.lane);
        }
        if (t.ended && t.kq.empty() && t.k >= 0) {
            close_fd(t.k);   // EOF after the last byte
            host.relay_ended(t.local, t.code);
        }
    }

    /// Keys from the keeper's end: to dev, when the link is up.
    void pull(Place& p, RTab& t) {
#if !MAYAG_OS_WINDOWS
        char buf[kInputChunk];
        for (;;) {
            const ssize_t n = ::recv(t.k, buf, sizeof buf, 0);
            if (n > 0) {
                // a key here for a tab another machine took meanwhile: whoever
                // types has it (§7.5) -- take it back, then the key
                if (!t.attached && !t.ended && p.up()) attach(p, t);
                if (t.attached && p.up()) {
                    std::string keys{buf, static_cast<std::size_t>(n)};
                    if (!t.hold) type(p, t, std::move(keys));
                    else t.held += keys;   // (changing links: after its `took`)
                }
                // else: dropped -- a late `rm` is worse than a lost one
                if (static_cast<std::size_t>(n) < sizeof buf || (t.hold && t.held.size() >= kMaxHeld)) break;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n == 0) t.shut = true;   // its end is closed: stop waiting on ours
            break;   // EAGAIN, or EOF (forget() follows)
        }
#else
        (void)p;
        (void)t;
#endif
    }

    // ── dev's messages ─────────────────────────────────────────────────────

    void on(Place& p, const thp::Hello& h) {
        // our own keeper answers there (this computer by another name, a port
        // forwarded back): its tabs are here already
        if (const auto inst = h.cap("instance"); inst && !inst->empty() && *inst == host.relay_instance()) {
            for (RTab& t : p.tabs) gone(p, t);
            p.ever_up = false;   // never tried again by itself
            drain_err(p);
            p.errtail.clear();
            drop(p, "it is this computer");
            host.relay_changed();
            return;
        }
        if (p.greeted) {
            // again: dev's keeper was replaced in place (or answers ours, said
            // again after our own upgrade) -- what it can do is what it says now
            p.who = h.who.substr(0, 128);
            p.pings = h.cap("ping").has_value();
            p.names = h.cap(ext::kTitleCap).has_value();
            p.peeks = h.cap(ext::kPeekCap).has_value();
            p.sizes = h.version >= 2 || h.cap(ext::kSizedCap).has_value();
            if (const bool y = h.cap(ext::kYieldCap).has_value(); y != p.yields) {
                p.yields = y;
                note("place " + p.name + (y ? ": its tabs can be asked for now (" : ": its tabs cannot be asked for any more (") + p.who + ")");
            }
            host.relay_changed();
            // a new binary there never heard what this one reads: told, once
            // (its answer names the same generation, and is not answered)
            if (std::string g{h.cap("x-hand-gen").value_or("")}; g != p.gen) {
                p.gen = std::move(g);
                p.send(hello());
            }
            return;
        }
        p.greeted = true;
        p.gen = std::string{h.cap("x-hand-gen").value_or("")};
        p.who = h.who.substr(0, 128);
        const std::string inst{h.cap("instance").value_or("")};
        if (!p.instance.empty() && !inst.empty() && inst != p.instance) {
            // dev's keeper is a new one (dev rebooted): the old tabs are gone,
            // and their ids mean nothing now -- except those it lists as
            // restored (THP §6.1): its `tabs`, next, says which
            p.reborn = true;
            for (RTab& t : p.tabs) t.counted = false;   // its count of our keys starts over
        }
        p.instance = inst;
        p.state = ext::PlaceInfo::State::up;
        p.detail.clear();
        p.tries = 0;
        p.pings = h.cap("ping").has_value();
        p.yields = h.cap(ext::kYieldCap).has_value();
        p.names = h.cap(ext::kTitleCap).has_value();
        p.peeks = h.cap(ext::kPeekCap).has_value();
        p.sizes = h.version >= 2 || h.cap(ext::kSizedCap).has_value();
        if (p.pings) ping(p);   // the round trip, at once
        if (!p.ever_up) note("place " + p.name + ": up (" + p.who + ")");
        else note("place " + p.name + ": back");
        p.ever_up = true;
        if (!p.reborn) send_ends(p);   // (else once its `tabs` says which ids still mean what they did)
        host.relay_changed();
    }

    void send_ends(Place& p) {
        for (const std::uint64_t id : p.ends) p.send(thp::End{.tab = TabId{id}});
    }

    void ping(Place& p) {
        p.send(thp::Ping{.id = ++p.ping_id});
        p.ping_out = true;
        p.ping_sent = Clock::now();
    }

    /// dev restarted: of our tabs there, those it restored go on (afresh: a
    /// snapshot of the old screen, a new shell below it); the rest are gone.
    void reborn(Place& p, const thp::Tabs& ts) {
        p.reborn = false;
        std::size_t kept = 0, gone = 0;
        std::erase_if(p.tabs, [&](RTab& t) {
            const auto i = std::ranges::find_if(ts.list, [&](const thp::TabInfo& x) { return x.id == t.remote; });
            if (i != ts.list.end() && i->state == thp::TabInfo::State::restored && !t.ended) {
                t.anew = true;
                t.attached = false;
                t.rat = 0;
                t.acked = 0;
                ++kept;
                return false;
            }
            if (t.k >= 0) {
                t.kq.clear();
                close_fd(t.k);
                host.relay_ended(t.local, -1);
            }
            ++gone;
            return true;
        });
        note("place " + p.name + ": it restarted; " + std::to_string(kept) + " tabs come back, " + std::to_string(gone) + " are gone");
    }

    /// It is not a tab of ours any more, though it may run on there.
    void gone(Place& p, RTab& t) {
        if (t.ended) return;
        if (t.attached && p.up()) {
            p.send(thp::Detach{.tab = TabId{t.remote}}, t.lane);
            if (t.to >= 0) p.send(thp::Detach{.tab = TabId{t.remote}}, t.to);
        }
        t.loose();
        t.ended = true;
        push(p, t);
    }

    void on(Place& p, const thp::Tabs& said_all) {
        // Only what runs on dev itself. What dev relays from elsewhere is that
        // machine's to list to us: two keepers that reach each other would list
        // each other's copies as new tabs, round and round, and ending a copy
        // ends the one real program (0.6.0). An older dev still says them, and
        // the copies taken from it before go now.
        thp::Tabs ts = said_all;
        std::erase_if(ts.list, [](const thp::TabInfo& i) { return !i.place.empty(); });
        bool changed = false;
        for (const thp::TabInfo& i : said_all.list)
            if (RTab* t = i.place.empty() ? nullptr : p.remote(i.id); t != nullptr && !t->ended) {
                gone(p, *t);
                changed = true;
            }
        // what was ended here and is listed no more is done
        std::erase_if(p.ends, [&](std::uint64_t id) {
            const auto i = std::ranges::find(ts.list, id, &thp::TabInfo::id);
            return i == ts.list.end() || (p.reborn && i->state != thp::TabInfo::State::restored);
        });
        if (p.reborn) {
            send_ends(p);
            reborn(p, ts);
        }
        for (const thp::TabInfo& said : ts.list) {
            RTab* t = p.remote(said.id);
            if (t == nullptr && said.state == thp::TabInfo::State::ended) continue;   // never ours: nothing to show
            if (t == nullptr && std::ranges::find(p.ends, said.id) != p.ends.end()) continue;   // ended here: it is going
            const thp::TabInfo i = tidy(said);
            if (t == nullptr) {
                if (p.tabs.size() >= kMaxPlaceTabs && p.refused_tabs) continue;   // (said, once: no room for more of its tabs)
                t = adopt(p, i);
                changed = true;
                if (t == nullptr) continue;
            } else if (t->title != i.title || t->cwd != i.cwd || t->program != i.program) {
                t->title = i.title;
                t->cwd = i.cwd;
                t->program = i.program;
                host.relay_meta(t->local, i);
            }
            // ours (and free there): shown again; another machine's window's, or
            // never ours: listed, not taken -- a window here asks for it (want)
            if (t->mine && i.state != thp::TabInfo::State::shown) attach(p, *t);
            const bool elsewhere = i.state == thp::TabInfo::State::shown && !t->attached;
            if (elsewhere != t->far_shown) {
                t->far_shown = elsewhere;
                if (elsewhere) t->lost = true;
                changed = true;
            }
        }
        changed = unlisted(p, ts, 0) || changed;
        if (changed) host.relay_changed();
    }

    /// A tab dev no longer lists is gone there (it ended unseen) -- when the
    /// link that shows it says so: its last output comes by that one, and the
    /// other link's listing may come before it.
    bool unlisted(Place& p, const thp::Tabs& ts, int lane) {
        bool changed = false;
        for (RTab& t : p.tabs) {
            if (t.ended || t.lane != lane) continue;
            const bool listed = std::ranges::any_of(ts.list, [&](const thp::TabInfo& i) { return i.id == t.remote && i.place.empty(); });
            if (!listed) {
                t.to = -1;
                t.ahead.clear();
                t.hold = false;
                t.held.clear();
                t.ended = true;
                push(p, t);
                changed = true;
            }
        }
        return changed;
    }

    void on(Place& p, const thp::Opened& o) {
        const auto it = p.opens.find(o.req);
        if (it == p.opens.end()) return;
        const Place::Pending w = it->second;
        p.opens.erase(it);
        if (o.tab == TabId::none) {
            host.relay_opened(w.link, w.req, TabId::none, o.error.empty() ? "it could not be opened there" : o.error);
            return;
        }
        RTab* t = p.remote(static_cast<std::uint64_t>(o.tab));
        if (t == nullptr) {   // before dev's `tabs` names it: adopt it now
            t = adopt(p, thp::TabInfo{.id = static_cast<std::uint64_t>(o.tab), .cols = 80, .rows = 24});
            if (t == nullptr) {
                host.relay_opened(w.link, w.req, TabId::none, "no room for it here");
                return;
            }
            attach(p, *t);
            host.relay_changed();
        }
        host.relay_opened(w.link, w.req, t->local, {});
    }

    /// The beginning of dev's next snapshot of a tab (ext part): kept until it comes.
    void on(Place& p, const ext::Part& k) {
        RTab* t = p.remote(k.tab);
        if (t == nullptr || t->ended || !t->attached) return;
        if (k.first != 0) t->parts.clear();
        if (t->parts.size() + k.data.data.size() > kMaxSnap) {
            drop(p, "it sent a screen larger than any is");
            return;
        }
        t->parts += k.data.data;
        t->parts_thin = k.thin != 0;
    }
    void on(Place& p, const thp::Snapshot& said) {
        RTab* t = p.remote(static_cast<std::uint64_t>(said.tab));
        // (one for a tab not shown on this link was never asked for)
        if (t == nullptr || t->ended || !t->attached || said.format != kVt) return;
        thp::Snapshot whole;
        if (!t->parts.empty()) {   // its data came in parts: this is the last of it
            whole = thp::Snapshot{.tab = said.tab, .at = said.at, .format = said.format, .cols = said.cols, .rows = said.rows,
                                  .data = {std::exchange(t->parts, {}) + said.data.data}};
        }
        const thp::Snapshot& s = whole.data.data.empty() ? said : whole;
        t->thin = std::exchange(t->parts_thin, false);
        // mid-stream: what came before is replaced -- and when that is more than a tab's
        // queue may hold (a snapshot upon a snapshot the socket has not taken), it is
        // dropped unsent: the reset that follows starts the screen over either way
        const bool over = !t->fresh;
        if (over) {
            if (t->kq.size() > kQueueCap) t->kq.clear();
            t->kq += kReset;
            t->kq += kFrame;
        }
        // made at another size than the window here has (a size said while the
        // attach waited for a window there, an older hand there): rewrapped to ours,
        // and ours said again -- the tab there may still be the size its screen says
        // (THP §8 rule 3; a host that sends no `took` is told here alone)
        if (s.cols >= 2 && s.rows >= 1 && s.cols <= kMaxSnapCols && s.rows <= kMaxSnapRows && (s.cols != t->cols || s.rows != t->rows)) {
            t->kq += fit(s.data.data, toe::Extent{s.cols, s.rows}, toe::Extent{t->cols, t->rows});
            p.send(thp::Size{.tab = s.tab, .cols = t->cols, .rows = t->rows, .px_w = t->px_w, .px_h = t->px_h}, t->lane);
        } else {
            t->kq += s.data.data;
        }
        if (over) t->kq += kFrameEnd;
        t->fresh = false;
        t->anew = false;
        t->lost = false;
        t->rat = s.at;
        t->acked = s.at;   // dev counts its window from here
        t->snap_ack = true;
        t->skip = 0;       // (its stream starts over here)
        const bool opened = std::exchange(t->opening, false);
        if (t->thin && !opened) t->loud_at = Clock::now();   // skipped ahead: it prints more than the link carries
        push(p, *t);
    }
    void on(Place& p, const thp::Out& o) {
        RTab* t = p.remote(static_cast<std::uint64_t>(o.tab));
        if (t == nullptr || t->ended || !t->attached) return;
        std::string_view rest{o.data.data};
        if (t->skip != 0) {   // (it changed links: the old one brought this much of the new one's stream)
            const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(t->skip, rest.size()));
            t->skip -= n;
            rest.remove_prefix(n);
            // ...which is read, as far as dev's window goes: said, or dev waits for
            // an ack of bytes that no later one of ours would cover
            t->acked = t->written();
            p.send(thp::Ack{.tab = o.tab, .upto = t->acked}, t->lane);
            if (rest.empty()) return;
        }
        if (t->unread() + rest.size() > kQueueCap) {
            // dev sent past the window it was given: not a peer to keep
            drop(p, "it sent more than it was allowed");
            return;
        }
        t->fresh = false;
        t->opening = false;
        t->rat += rest.size();
        if (const auto now = Clock::now(); now - t->span_at >= kLoudSpan) {
            t->span_at = now;
            t->span_n = rest.size();
        } else if ((t->span_n += rest.size()) >= kLoud) {
            t->loud_at = now;
        }
#if !MAYAG_OS_WINDOWS
        // the common case -- nothing queued -- goes straight into the socket, no copy
        while (t->kq.empty() && !rest.empty() && t->k >= 0) {
            const ssize_t n = ::send(t->k, rest.data(), rest.size(), MSG_NOSIGNAL);
            if (n > 0) rest.remove_prefix(static_cast<std::size_t>(n));
            else if (n < 0 && errno == EINTR) continue;
            else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            else rest = {};   // the keeper closed its end
        }
#endif
        t->kq += rest;
        push(p, *t);
    }
    void on(Place& p, const thp::Ended& e) {
        RTab* t = p.remote(static_cast<std::uint64_t>(e.tab));
        if (t == nullptr || t->ended) return;
        t->to = -1;   // (asked of its other link meanwhile: nothing more comes of it there)
        t->ahead.clear();
        t->hold = false;
        t->held.clear();
        t->ended = true;
        t->code = e.code;
        push(p, *t);
        host.relay_changed();
    }
    void on(Place& p, const thp::Meta& m) {
        RTab* t = p.remote(static_cast<std::uint64_t>(m.tab));
        if (t == nullptr) return;
        std::string title = tidy(m.title, kMaxTitle), cwd = tidy(m.cwd, kMaxCwd), program = tidy(m.program, kMaxProgram);
        if (title == t->title && cwd == t->cwd && program == t->program) return;   // (said again: nothing to pass on)
        t->title = std::move(title);
        t->cwd = std::move(cwd);
        t->program = std::move(program);
        host.relay_meta(t->local, thp::TabInfo{.id = t->remote, .title = t->title, .cwd = t->cwd, .program = t->program,
                                               .cols = t->cols, .rows = t->rows});
    }
    void on(Place& p, const thp::Error& e) {
        if (e.tab == TabId::none) {
            note("place " + p.name + ": it says: " + e.text.substr(0, 200));
            return;
        }
        RTab* t = p.remote(static_cast<std::uint64_t>(e.tab));
        if (t == nullptr) return;
        if (e.code == thp::code::no_tab) {   // no such tab: it is gone there
            t->ended = true;
            push(p, *t);
            host.relay_changed();
        } else if (e.code == thp::code::taken) {   // another window there took it (another machine): it shows there now
            t->loose();
            t->mine = false;
            t->far_shown = true;
            t->lost = true;
            host.relay_changed();
            note("place " + p.name + ": tab " + std::to_string(t->remote) + " taken by another window there");
        } else if (e.code == thp::code::busy) {   // the window that has it did not let go: still there, not here
            t->loose();
            t->mine = false;
            t->far_shown = true;
            // why, in its keeper's words: the window here that asked says so (PlaceInfo::refused)
            p.refused_tab = static_cast<std::uint64_t>(t->local);
            p.refused = tidy(e.text, 200);
            ++p.refusals;
            host.relay_changed();
            note("place " + p.name + ": tab " + std::to_string(t->remote) + " not had: " + e.text.substr(0, 200));
        } else {
            note("place " + p.name + ": tab " + std::to_string(t->remote) + ": " + e.text.substr(0, 200));
        }
    }
    void on(Place& p, const thp::Bye&) { drop(p, "it said goodbye"); }
    void on(Place& p, const thp::Ping& g) { p.send(thp::Pong{.id = g.id}); }
    void on(Place& p, const thp::Pong& g) {
        for (RTab& t : p.tabs)
            if (t.deaf == g.id) t.deaf = 0;
        if (!p.ping_out || g.id != p.ping_id) return;
        p.ping_out = false;
        const auto ms = static_cast<std::uint32_t>(std::max<std::int64_t>(
            1, std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - p.ping_sent).count()));
        // told when it changes enough to read differently
        const bool news = p.rtt_ms == 0 || ms * 4 < p.rtt_ms * 3 || ms * 3 > p.rtt_ms * 4;
        p.rtt_ms = ms;
        if (news) host.relay_changed();
    }
    /// THP §5.2: on each attach, how much of our typing dev took. Keys past
    /// it died with the last link: sent again only if just typed, else told.
    void on(Place& p, const thp::Took& k) {
        RTab* t = p.remote(static_cast<std::uint64_t>(k.tab));
        if (t == nullptr) return;
        took(p, *t, k);
        release(p, *t);   // (it changed links: what was typed meanwhile, after the keys this may have sent again)
    }
    void took(Place& p, RTab& tab, const thp::Took& k) {
        RTab* t = &tab;
        // the attach is granted (it may have waited for a window there to let
        // go): the size the window here has now, in case it changed meanwhile
        // -- a size said while an attach waits is not heard by an older hand
        if (t->attached)
            p.send(thp::Size{.tab = k.tab, .cols = t->cols, .rows = t->rows, .px_w = t->px_w, .px_h = t->px_h}, t->lane);
        // keys sent since the attach went on the new link, after it: they arrive
        const std::uint64_t since = t->counted ? t->sent - t->at_attach : 0;
        if (!t->counted || k.upto >= t->at_attach) {   // all of it arrived (or another window typed too)
            t->counted = true;
            t->sent = k.upto + since;
            std::erase_if(t->recent, [&](const RTab::Key& key) { return key.at < t->at_attach; });
            for (RTab::Key& key : t->recent) key.at = key.at - t->at_attach + k.upto;
            return;
        }
        const std::uint64_t lost = t->at_attach - k.upto;
        // again only if every lost byte is here and was typed a moment ago --
        // and nothing typed since went ahead of them (they would land after it)
        std::string again;
        bool fresh = since == 0;
        const auto now = Clock::now();
        std::uint64_t at = k.upto;
        for (const RTab::Key& key : t->recent) {
            if (!fresh) break;
            const std::uint64_t end = key.at + key.bytes.size();
            if (end <= at) continue;
            if (key.at > at || now - key.when > kFreshKeys) {
                fresh = false;
                break;
            }
            again += key.bytes.substr(static_cast<std::size_t>(at - key.at));
            at = end;
        }
        if (fresh && at == t->at_attach && !again.empty()) {
            // (they stay among its last keys: this link may die under them too)
            p.send(thp::In{.tab = k.tab, .data = {std::move(again)}}, t->lane);
            note("place " + p.name + ": " + std::to_string(lost) + " key bytes lost in the drop, sent again");
            return;
        }
        t->recent.clear();
        t->sent = k.upto + since;
        p.lost = static_cast<std::uint32_t>(std::min<std::uint64_t>(std::uint64_t{p.lost} + lost, 1u << 30));   // a running total: a window says each rise
        note("place " + p.name + ": " + std::to_string(lost) + " key bytes typed as the link dropped never arrived");
        host.relay_changed();
    }
    void on(Place& p, const thp::Mode& m) {
        if (const RTab* t = p.remote(static_cast<std::uint64_t>(m.tab)); t != nullptr) host.relay_mode(t->local, m.flags);
    }
    /// dev's tabs that only another computer shows, and which computer: one
    /// it lists as shown and not here is in a window of dev's own.
    void on(Place& p, const ext::Lent& l) {
        bool changed = false;
        for (RTab& t : p.tabs) {
            const auto it = std::ranges::find_if(l.list, [&](const ext::OpenTab& o) { return o.tab == t.remote; });
            std::string by = it == l.list.end() ? std::string{} : it->by.substr(0, 64);
            if (by != t.far_by) {
                t.far_by = std::move(by);
                changed = changed || (t.far_shown && !t.attached);
            }
        }
        if (changed) host.relay_changed();
    }
    /// A look at `t`, asked of dev for `asks`.
    void send_look(Place& p, const RTab& t, std::vector<Place::PeekAsk> asks, std::uint64_t have, bool wait) {
        const std::uint32_t id = p.next_peek++;
        p.peeks_out[id] = Place::PeekOut{.local = static_cast<std::uint64_t>(t.local), .have = have, .wait = wait, .when = Clock::now(), .asks = std::move(asks)};
        p.send(ext::Peek{.req = id, .tab = t.remote, .have = have, .wait = wait ? std::uint8_t{1} : std::uint8_t{0}});
    }
    /// dev's answer to a look we passed on: back to every window that asked, as
    /// this keeper's tab. One we never asked for (or gave up on) is dropped.
    void on(Place& p, const ext::Peeked& k) {
        using S = ext::Peeked::State;
        const auto it = p.peeks_out.find(k.req);
        if (it == p.peeks_out.end()) return;
        const Place::PeekOut o = std::move(it->second);
        p.peeks_out.erase(it);
        const auto t = std::ranges::find_if(p.tabs, [&](const RTab& x) { return static_cast<std::uint64_t>(x.local) == o.local; });
        std::string bad;   // a screen that cannot be passed on, and why
        if (k.state == S::screen) {
            // (the pack's own size is what unpacking allocates for: it must be the one said)
            const toe::Extent made = toe::term::pack_size(k.data.data);
            if (k.data.data.size() > kMaxPeekData) bad = "its screen is too much to preview";
            else if (k.cols == 0 || k.rows == 0 || made.cols != k.cols || made.rows != k.rows) bad = "its screen could not be read";
        }
        // the size the askers here last had it at: one that has this very moment of it, at that size, has this screen
        const bool resized = t == p.tabs.end() || t->look_cols != k.cols || t->look_rows != k.rows;
        std::vector<Place::PeekAsk> again;   // asked about another moment of it than dev was: they need its screen
        for (const Place::PeekAsk& a : o.asks) {
            ext::Peeked out{.req = a.req, .tab = o.local, .state = k.state, .at = k.at, .cols = k.cols, .rows = k.rows, .why = k.why.substr(0, 128)};
            if (k.state == S::screen) {
                if (!bad.empty()) out = ext::Peeked{.req = a.req, .tab = o.local, .why = bad};
                else if (a.have == k.at && a.have != o.have && !resized) out.state = S::same;   // (asked for another's sake: this one has it)
                else out.data = k.data;
            } else if (k.state == S::same) {
                if (a.have != o.have) {
                    again.push_back(a);
                    continue;
                }
            } else {
                out.state = S::none;
            }
            host.relay_peeked(a.link, out);
        }
        if (k.state == S::screen && bad.empty() && t != p.tabs.end()) {
            t->look_cols = k.cols;
            t->look_rows = k.rows;
        }
        if (again.empty()) return;
        if (t != p.tabs.end() && !t->ended && p.up() && p.peeks_out.size() < kMaxPeeksOut) return send_look(p, *t, std::move(again), toe::thp::kNothing, false);
        for (const Place::PeekAsk& a : again) host.relay_peeked(a.link, ext::Peeked{.req = a.req, .tab = o.local, .why = "it is not answering"});
    }
    template <class M>
    void on(Place&, const M&) {}   // sized, layout, channels, ports: not relayed (yet)

    // ── which link said it ─────────────────────────────────────────────────

    /// The tab a message is of, when it is part of that tab's stream on the
    /// link that shows it (not what a place says of itself, or of all its tabs).
    template <class M>
    [[nodiscard]] static std::optional<std::uint64_t> tab_of(const M& m) {
        if constexpr (std::same_as<M, ext::Part>) {
            return m.tab;
        } else if constexpr (std::same_as<M, thp::Error>) {
            if (m.tab == TabId::none) return std::nullopt;
            return static_cast<std::uint64_t>(m.tab);
        } else if constexpr (std::same_as<M, thp::Out> || std::same_as<M, thp::Snapshot> || std::same_as<M, thp::Took> || std::same_as<M, thp::Mode> ||
                             std::same_as<M, thp::Ended> || std::same_as<M, thp::Meta>) {
            return static_cast<std::uint64_t>(m.tab);
        } else {
            return std::nullopt;
        }
    }
    template <class M>
    [[nodiscard]] static std::size_t weight(const M& m) {
        if constexpr (requires { m.data.data.size(); }) return m.data.data.size() + 64;
        else return 64;
    }

    /// A message of `lane` (0: the place's first link, 1: its second). A tab's
    /// stream is heard from the link it is on; from the one it is moving to,
    /// kept until the one it is on says `taken` (move).
    template <class M>
    void hear(Place& p, int lane, const M& m) {
        const auto id = tab_of(m);
        if (!id) {
            if (lane == 0) on(p, m);
            else on_second(p, m);
            return;
        }
        RTab* t = p.remote(*id);
        if (t != nullptr && t->deaf != 0 && lane == 0) return;   // (asked for by the image before this one)
        if (t == nullptr || (t->lane == lane && t->to < 0 && Clock::time_point{} == t->ours_until)) {   // (the common case)
            if (lane == 0 || t != nullptr) on(p, m);
            return;
        }
        if (t->lane == lane) {
            if constexpr (std::same_as<M, thp::Error>) {
                if (m.code == thp::code::taken && !t->ended) {
                    if (t->to >= 0) return join(p, *t);   // by the link we asked: it goes on there
                    if (Clock::now() < t->ours_until) {   // by a link of ours that went since: shown again here
                        t->ours_until = {};
                        t->loose();
                        attach(p, *t);
                        // keys typed since dev's keeper gave it to that link were not taken:
                        // its `took` says which, before more are typed after them
                        if (t->attached) keep_keys(*t);
                        return;
                    }
                }
            }
            on(p, m);
            return;
        }
        if (t->to != lane || t->ended) return;   // of a link it is not on: nothing of it is expected there
        if constexpr (std::same_as<M, thp::Error>) {
            call_off(p, *t, false);   // it is not had there: it stays here
        } else {
            t->ahead_n += weight(m);
            if (t->ahead_n > kQueueCap + kMaxSnap) return drop(p, "it sent more than it was allowed");
            t->ahead.emplace_back(m);
        }
    }

    // What the second link says of itself. Of the place it says what the first
    // does (its tabs, who shows them, its places): heard there.
    void on_second(Place& p, const thp::Hello& h) {
        Second& b = p.second;
        std::string gen{h.cap("x-hand-gen").value_or("")};
        if (b.greeted) {   // again: dev's keeper was replaced in place -- told what this one reads, once (as the first link is)
            if (gen != b.gen) {
                b.gen = std::move(gen);
                p.send(hello(), 1);
            }
            return;
        }
        if (const auto inst = h.cap("instance"); !inst || inst->empty() || *inst != p.instance) {
            b.cannot = true;
            second_drop(p, "another keeper answers it");
            return;
        }
        b.greeted = true;
        b.gen = std::move(gen);
        b.pings = h.cap("ping").has_value();
        b.idle_since = Clock::now();
        note("place " + p.name + ": a second link, for the tabs that print most (pid " + std::to_string(b.pid) + ")");
    }
    void on_second(Place& p, const thp::Ping& g) { p.send(thp::Pong{.id = g.id}, 1); }
    void on_second(Place& p, const thp::Pong& g) {
        if (g.id == p.second.ping_id) p.second.ping_out = false;
    }
    void on_second(Place& p, const thp::Bye&) { second_drop(p, "it said goodbye"); }
    void on_second(Place& p, const thp::Tabs& ts) {
        if (unlisted(p, ts, 1)) host.relay_changed();
    }
    template <class M>
    void on_second(Place&, const M&) {}

    void serve_second(Place& p) {
        Second& b = p.second;
        scratch.clear();
        const int was = std::exchange(from, 1);
        struct Back {
            int& from;
            int was;
            ~Back() { from = was; }
        } back{from, was};
        if (b.conn.read(scratch) < 0) return second_drop(p, "it closed");
        if (!scratch.empty()) b.heard = Clock::now();
        b.in.feed(scratch);
        while (b.conn.ok()) {
            auto m = b.in.next();
            if (!m) break;
            if (!b.greeted && !std::holds_alternative<thp::Hello>(*m)) return second_drop(p, "it is not a THP host");
            std::visit([&](const auto& msg) { hear(p, 1, msg); }, *m);
        }
        if (b.conn.ok() && b.in.bad()) return second_drop(p, "it is not speaking THP");
        if (b.conn.ok() && b.conn.queued() > kMaxUnsent) second_drop(p, "it stopped reading");
    }

    /// Which link each of the place's tabs is on, as they print now: one that
    /// floods while another is shown goes by the second (made when first
    /// wanted), and back when it has gone quiet.
    void sort(Place& p, Clock::time_point now) {
        Second& b = p.second;
        if (!p.up()) return;
        // keys held for a `took` that has not come: they go, where the tab is
        for (RTab& t : p.tabs)
            if (t.hold && now - t.hold_at >= kHoldMost) {
                if (t.to >= 0) call_off(p, t, true);
                else release(p, t);
            }
        const auto loud = [&](const RTab& t) { return t.loud_at != Clock::time_point{} && now - t.loud_at < kCalm; };
        const auto shown = [](const RTab& t) { return t.attached && !t.ended; };
        const auto free = [&](const RTab& t) { return t.to < 0 && !t.hold && now >= t.stay_until; };
        std::size_t on_it = 0, floods = 0, quiet = 0;
        for (RTab& t : p.tabs) {
            if (!shown(t)) continue;
            if (t.lane == 1 && t.to < 0 && !loud(t) && free(t)) move(p, t, 0);   // gone quiet: back
            on_it += t.lane == 1 || t.to == 1 ? 1 : 0;
            floods += t.lane == 0 && t.to < 0 && loud(t) && free(t) ? 1 : 0;
            quiet += t.lane == 0 && !loud(t) ? 1 : 0;
        }
        // a flood on the first link beside a tab that is not one: out of its way
        if (floods != 0 && quiet != 0 && seconds && p.pings && p.sizes && !b.cannot) {
            if (b.greeted) {
                for (RTab& t : p.tabs)
                    if (shown(t) && t.lane == 0 && t.to < 0 && loud(t) && free(t)) {
                        move(p, t, 1);
                        ++on_it;
                    }
            } else if (!b.conn.ok() && now >= b.again_at) {
                second_start(p);
            }
        }
        if (!b.greeted) return;
        if (on_it != 0) {
            b.idle_since = now;
        } else if (now - b.idle_since >= kSecondIdle) {
            note("place " + p.name + ": its second link is closed (nothing floods)");
            second_stop(p);
        }
    }

    void serve(Place& p) {
        scratch.clear();
        const int r = p.conn.read(scratch);
        if (r < 0) {
            drop(p, "the link closed");
            return;
        }
        if (!scratch.empty()) p.heard = Clock::now();
        p.in.feed(scratch);
        while (p.conn.ok()) {
            auto m = p.in.next();
            if (!m) break;
            if (!p.greeted && !std::holds_alternative<thp::Hello>(*m)) {
                drop(p, "it is not a THP host");
                return;
            }
            std::visit([&](const auto& msg) { hear(p, 0, msg); }, *m);
        }
        if (p.conn.ok() && p.in.bad()) drop(p, "it is not speaking THP");
        // what we answer it with (pongs, acks) must be read too: a peer that sends and
        // never reads would have this keeper queue for it without end
        if (p.conn.ok() && p.conn.queued() > kMaxUnsent) drop(p, "it stopped reading");
    }
};

// ═════════════════════════════════════════════════════════════════════════════

Relay::Relay(Host& host, std::string address, std::string exe)
    : p_(std::make_unique<Impl>(host, std::move(address), std::move(exe))) {}
Relay::~Relay() = default;

void Relay::second(bool on) { p_->seconds = on; }

bool Relay::reach(const std::string& name, std::vector<std::string> argv, std::string* why) {
    const auto fail = [&](std::string w) {
        if (why != nullptr) *why = std::move(w);
        return false;
    };
    if (name.empty() || name.size() > 64 || name.find('/') != std::string::npos) return fail("not a place name");
    Place* p = p_->place(name);
    if (p == nullptr) {
        if (argv.empty()) return fail("no way to reach " + name + " is known");
        if (p_->places.size() >= kMaxPlaces) return fail("this keeper reaches " + std::to_string(kMaxPlaces) + " places already");
        p_->places.push_back(Place{});
        p = &p_->places.back();
        p->name = name;
    } else if (p->up() || (p->state == ext::PlaceInfo::State::connecting && p->conn.ok())) {
        if (!argv.empty()) p->argv = std::move(argv);   // the next time
        return true;
    }
    if (!argv.empty()) p->argv = std::move(argv);
    p->tries = 0;
    const bool ok = p_->start(*p);
    p_->host.relay_changed();
    return ok || fail(p->detail);
}

void Relay::leave(const std::string& name) {
    Place* p = p_->place(name);
    if (p == nullptr) return;
    if (p->greeted) p->send(thp::Bye{});
    (void)p->conn.flush();
    p_->stop(*p);
    for (auto& [req, w] : p->opens) p_->host.relay_opened(w.link, w.req, TabId::none, name + " was left");
    for (RTab& t : p->tabs) {
        t.kq.clear();
        t.ended = true;
        close_fd(t.k);
        p_->host.relay_ended(t.local, -1);
    }
    std::erase_if(p_->places, [&](const Place& x) { return x.name == name; });
    p_->note("place " + name + ": left");
    p_->host.relay_changed();
}

void Relay::open(std::uint64_t link, const toe::thp::Open& o) {
    const std::string& name = o.place;
    Place* p = p_->place(name);
    if (p == nullptr || !p->up()) {
        p_->host.relay_opened(link, o.req, TabId::none, p == nullptr ? name + " is not a place this keeper reaches" : name + " is not connected");
        return;
    }
    if (p->opens.size() >= kMaxOpens || p->tabs.size() >= kMaxPlaceTabs) {
        p_->host.relay_opened(link, o.req, TabId::none, p->opens.size() >= kMaxOpens ? name + " is not answering" : "too many tabs of " + name + " are open here");
        return;
    }
    const std::uint32_t req = p->next_req++;
    p->opens[req] = Place::Pending{link, o.req, Clock::now()};
    toe::thp::Open up = o;
    up.req = req;
    up.place.clear();   // dev's own
    up.flags &= static_cast<std::uint8_t>(~toe::thp::Open::kEphemeral);   // ephemeral here: our link to dev is not the window's
    p->send(up);
}

bool Relay::owns(TabId tab) const { return p_->find(tab).second != nullptr; }

void Relay::want(TabId tab) {
    auto [p, t] = p_->find(tab);
    if (t != nullptr && !t->attached && !t->ended && p->up()) {
        p_->attach(*p, *t);
        const bool was = std::exchange(t->far_shown, false);
        t->mine = true;   // asked for here: shown again here after a drop too
        if (was) p_->host.relay_changed();
    }
}

void Relay::name(TabId tab, const std::string& title) {
    auto [p, t] = p_->find(tab);
    if (t == nullptr || t->ended || t->title == title) return;
    t->title = title;
    if (p->up() && p->names && t->attached) p->send(ext::Named{.tab = t->remote, .title = title}, t->lane);
}

void Relay::peek(std::uint64_t link, std::uint32_t req, TabId tab, std::uint64_t have, bool wait) {
    auto [p, t] = p_->find(tab);
    const auto no = [&](std::string why) {
        p_->host.relay_peeked(link, ext::Peeked{.req = req, .tab = static_cast<std::uint64_t>(tab), .why = std::move(why)});
    };
    if (t == nullptr || t->ended) return no("no such tab");
    if (!p->up()) return no("its link is down");
    if (!p->peeks) return no("hand there is older: it shows no preview");
    const auto now = Clock::now();
    std::erase_if(p->peeks_out, [&](const auto& kv) { return now - kv.second.when > kPeekWait; });   // never answered: given up on
    const std::uint64_t local = static_cast<std::uint64_t>(tab);
    const Place::PeekAsk ask{.link = link, .req = req, .have = have, .wait = wait};
    constexpr std::size_t kMaxAsks = 16;   // askers of one look
    // one look of a tab at dev at a time, whoever asks here (Place::PeekOut)
    if (const auto out = std::ranges::find_if(p->peeks_out, [&](const auto& kv) { return kv.second.local == local; }); out != p->peeks_out.end()) {
        Place::PeekOut& o = out->second;
        const auto mine = std::ranges::find_if(o.asks, [&](const Place::PeekAsk& a) { return a.link == link; });   // (asked again before its answer: that answer is the new one's)
        const auto join = [&] {
            if (mine != o.asks.end()) *mine = ask;
            else if (o.asks.size() < kMaxAsks) o.asks.push_back(ask);
            else no("it is not answering");
        };
        if (o.have == toe::thp::kNothing && !o.wait) return join();   // its whole screen is on its way: this one's too
        if (o.have == have) {
            // held there because it has not changed since: so it has not for one that would not wait
            if (o.wait && !wait && mine == o.asks.end())
                return p_->host.relay_peeked(link, ext::Peeked{.req = req, .tab = local, .state = ext::Peeked::State::same, .at = have, .cols = t->cols, .rows = t->rows});
            return join();
        }
        // asked about another moment of it than dev is: its screen, from scratch, for all of them
        std::vector<Place::PeekAsk> asks = std::move(o.asks);
        p->peeks_out.erase(out);
        if (const auto me = std::ranges::find_if(asks, [&](const Place::PeekAsk& a) { return a.link == link; }); me != asks.end()) *me = ask;
        else if (asks.size() < kMaxAsks) asks.push_back(ask);
        else no("it is not answering");
        return p_->send_look(*p, *t, std::move(asks), toe::thp::kNothing, false);
    }
    if (p->peeks_out.size() >= kMaxPeeksOut) return no("it is not answering");
    p_->send_look(*p, *t, {ask}, have, wait);
}

bool Relay::elsewhere(TabId tab) const {
    const auto [p, t] = p_->find(tab);
    return t != nullptr && t->far_shown && !t->attached;
}

void Relay::resize(TabId tab, std::uint16_t cols, std::uint16_t rows, std::uint16_t px_w, std::uint16_t px_h) {
    auto [p, t] = p_->find(tab);
    if (t == nullptr) return;
    t->cols = cols;
    t->rows = rows;
    if (px_w > 0) t->px_w = px_w;
    if (px_h > 0) t->px_h = px_h;
    if (!t->attached || !p->up()) return;
    const toe::thp::Size size{.tab = TabId{t->remote}, .cols = cols, .rows = rows, .px_w = px_w, .px_h = px_h};
    p->send(size, t->lane);
    if (t->to >= 0) p->send(size, t->to);   // (changing links: whichever has it when this arrives)
}

void Relay::end(TabId tab) {
    auto [p, t] = p_->find(tab);
    if (t == nullptr || t->ended) return;
    if (p->up()) p->send(toe::thp::End{.tab = TabId{t->remote}});
    p->ends.push_back(t->remote);   // said again when the link is back, if it is still there then
}

void Relay::forget(TabId tab) {
    for (Place& p : p_->places)
        std::erase_if(p.tabs, [&](RTab& t) {
            if (t.local != tab) return false;
            close_fd(t.k);
            if (t.attached && p.up() && !t.ended) {
                p.send(toe::thp::Detach{.tab = TabId{t.remote}}, t.lane);
                if (t.to >= 0) p.send(toe::thp::Detach{.tab = TabId{t.remote}}, t.to);
            }
            return true;
        });
}

std::vector<ext::PlaceInfo> Relay::places() const {
    std::vector<ext::PlaceInfo> out;
    for (const Place& p : p_->places) {
        ext::PlaceInfo i{.name = p.name, .state = p.state, .detail = p.detail,
                         .tabs = static_cast<std::uint32_t>(std::ranges::count_if(p.tabs, [](const RTab& t) { return !t.ended; })),
                         .who = p.who, .rtt_ms = p.up() ? p.rtt_ms : 0, .lost = p.lost, .instance = p.instance};
        for (const RTab& t : p.tabs) {
            if (t.ended) continue;
            i.runs.emplace_back(static_cast<std::uint64_t>(t.local), t.remote);
            if (t.far_shown && !t.attached) {
                i.elsewhere.push_back(static_cast<std::uint64_t>(t.local));
                if (p.up() && p.yields)
                    i.open.push_back(ext::OpenTab{.tab = static_cast<std::uint64_t>(t.local), .title = t.title, .cwd = t.cwd, .program = t.program, .by = t.far_by});
            }
        }
        // one machine reached by two names (an alias and its address): the same keeper answers both,
        // and still does while a link of them is down. The first name whose link is up speaks for it
        if (!p.instance.empty()) {
            const Place* one = nullptr;
            for (const Place& q : p_->places)
                if (q.instance == p.instance && (one == nullptr || (q.up() && !one->up()))) one = &q;
            if (one != &p) i.same = one->name;
        }
        i.refused_tab = p.refused_tab;
        i.refused = p.refused;
        i.refusals = p.refusals;
        out.push_back(std::move(i));
    }
    return out;
}

std::size_t Relay::live() const {
    return static_cast<std::size_t>(std::ranges::count_if(p_->places, [](const Place& p) { return p.state != ext::PlaceInfo::State::failed; }));
}

Relay::Run Relay::run(const std::string& name) const {
    const auto p = std::ranges::find_if(p_->places, [&](const Place& x) { return x.name == name; });
    if (p == p_->places.end()) return {};
    return Run{.id = p->run, .live = p->conn.ok(), .up = p->up()};
}

void Relay::waits(std::vector<ipc::Wait>& ws, std::vector<std::uint64_t>& tags) {
    for (std::size_t i = 0; i < p_->places.size(); ++i) {
        Place& p = p_->places[i];
        if (p.conn.ok()) {
            ws.push_back({p.conn.readable(), false});
            tags.push_back(tag(Tag::link_in, i));
            if (const auto h = p.conn.writable(); h != -1) {
                ws.push_back({h, true});
                tags.push_back(tag(Tag::link_out, i));
            }
        }
        if (p.err >= 0) {
            ws.push_back({p.err, false});
            tags.push_back(tag(Tag::err_in, i));
        }
        if (Second& b = p.second; b.conn.ok()) {
            ws.push_back({b.conn.readable(), false});
            tags.push_back(tag(Tag::second_in, i));
            if (const auto h = b.conn.writable(); h != -1) {
                ws.push_back({h, true});
                tags.push_back(tag(Tag::second_out, i));
            }
        }
        if (p.second.err >= 0) {
            ws.push_back({p.second.err, false});
            tags.push_back(tag(Tag::second_err, i));
        }
        for (std::size_t j = 0; j < p.tabs.size(); ++j) {
            const RTab& t = p.tabs[j];
            if (t.k < 0) continue;
            // (changing links with a paste held: no more is read until its keys go again)
            if (!t.shut && !(t.hold && t.held.size() >= kMaxHeld)) {
                ws.push_back({t.k, false});
                tags.push_back(tag(Tag::tab_in, i, j));
            }
            if (!t.kq.empty()) {
                ws.push_back({t.k, true});
                tags.push_back(tag(Tag::tab_out, i, j));
            }
        }
    }
}

void Relay::ready(std::uint64_t tg) {
    const auto kind = static_cast<Tag>(tg >> 56);
    const std::size_t i = (tg >> 32) & 0xffffff, j = tg & 0xffffffffu;
    if (i >= p_->places.size()) return;   // the lists changed this turn: next turn asks again
    Place& p = p_->places[i];
    switch (kind) {
        case Tag::link_in:
            if (p.conn.ok()) p_->serve(p);
            break;
        case Tag::link_out:
            if (p.conn.ok() && !p.conn.flush()) p_->drop(p, "the link broke");
            break;
        case Tag::err_in: p_->drain_err(p); break;
        case Tag::second_in:
            if (p.second.conn.ok()) p_->serve_second(p);
            break;
        case Tag::second_out:
            if (p.second.conn.ok() && !p.second.conn.flush()) p_->second_drop(p, "it broke");
            break;
        case Tag::second_err: p_->second_err(p); break;
        case Tag::tab_in:
            if (j < p.tabs.size() && p.tabs[j].k >= 0) p_->pull(p, p.tabs[j]);
            break;
        case Tag::tab_out:
            if (j < p.tabs.size()) p_->push(p, p.tabs[j]);
            break;
    }
}

Relay::Clock::time_point Relay::due(Clock::time_point d) const {
    for (const Place& p : p_->places) {
        if (p.state == ext::PlaceInfo::State::retrying && !p.conn.ok()) d = std::min(d, p.retry_at);
        if (p.up() && p.pings) d = std::min(d, p.heard + (p.ping_out ? kDead : kQuiet));
        if (p.conn.ok() && !p.greeted) d = std::min(d, p.hello_by);
        for (const auto& [req, w] : p.opens) d = std::min(d, w.when + kOpenWait);
        for (const RTab& t : p.tabs)
            if (t.hold) d = std::min(d, t.hold_at + kHoldMost);
        const Second& b = p.second;
        if (b.conn.ok() && !b.greeted) d = std::min(d, b.hello_by);
        if (!b.greeted) continue;
        if (b.pings) d = std::min(d, b.heard + (b.ping_out ? kDead : kQuiet));
        bool on_it = false;
        for (const RTab& t : p.tabs)
            if (t.attached && !t.ended && t.lane == 1) {
                on_it = true;
                if (t.to < 0 && !t.hold) d = std::min(d, std::max(t.loud_at + kCalm, t.stay_until));   // back when it has gone quiet
            }
        if (!on_it) d = std::min(d, b.idle_since + kSecondIdle);
    }
    if (!p_->leaving.empty()) d = std::min(d, Clock::now() + 50ms);
    return d;
}

void Relay::tick(Clock::time_point now) {
#if !MAYAG_OS_WINDOWS
    // commands that are leaving: reaped; a TERM, then a KILL, if they linger
    using mayag::os::child_signal;
    std::erase_if(p_->leaving, [&](Leaving& l) {
        const auto id = static_cast<std::uint64_t>(l.pid);
        if (const auto st = mayag::os::reap_child(id); st || st.error().code == std::errc::no_child_process) return true;
        if (l.stage == 0 && now - l.since >= kLeaveEof) {
            mayag::os::signal_child(id, child_signal::terminate);
            l.stage = 1;
            l.since = now;
        } else if (l.stage == 1 && now - l.since >= kKillGrace) {
            mayag::os::signal_child(id, child_signal::kill);
            l.stage = 2;
        }
        return false;
    });
    // a command that exited on its own: its link is done (serve sees the
    // EOF too; this catches one that closed stdout but lingers)
    const auto how = [](const mayag::os::exit_status& st) {
        return st.how == mayag::os::exit_status::kind::exited ? "it exited (" + std::to_string(st.code) + ")" : std::string{"it was killed"};
    };
    for (Place& p : p_->places)
        if (p.pid > 0) {
            if (const auto st = mayag::os::reap_child(static_cast<std::uint64_t>(p.pid))) {
                p.pid = -1;
                if (p.conn.ok()) {
                    // what it wrote before going is still to be read
                    p_->serve(p);
                    if (p.conn.ok()) p_->drop(p, how(*st));
                }
            }
        }
    for (Place& p : p_->places)
        if (Second& b = p.second; b.pid > 0) {
            if (const auto st = mayag::os::reap_child(static_cast<std::uint64_t>(b.pid))) {
                b.pid = -1;
                if (b.conn.ok()) {
                    p_->serve_second(p);   // what it wrote before going is still to be read
                    if (b.conn.ok()) p_->second_drop(p, how(*st));
                }
            }
        }
#endif
    // THP §7.1: a quiet link is asked; one that brings nothing at all is dead
    // (a hung keeper there, a link ssh still thinks is fine)
    for (Place& p : p_->places) {
        // reached, and no hello: ssh is still asking the user (waited for), or what
        // answers there is no keeper -- it would stay "connecting" for ever
        if (p.conn.ok() && !p.greeted && now >= p.hello_by) {
            if (p_->host.relay_asking(p.name)) p.hello_by = now + kHelloWait;
            else p_->drop(p, "it never said hello");
        }
        // an open it never answered: the window that asked hears so
        for (auto it = p.opens.begin(); it != p.opens.end();) {
            if (now - it->second.when < kOpenWait) {
                ++it;
                continue;
            }
            const Place::Pending w = it->second;
            it = p.opens.erase(it);
            p_->host.relay_opened(w.link, w.req, TabId::none, p.name + " did not answer");
        }
        if (!p.up() || !p.pings || !p.conn.ok()) continue;
        if (now - p.heard >= kDead) p_->drop(p, "it stopped answering");
        else if (now - p.heard >= kQuiet && !p.ping_out) p_->ping(p);
    }
    // the second links: as the first, and which tab goes by which
    for (Place& p : p_->places) {
        Second& b = p.second;
        if (b.conn.ok() && !b.greeted && now >= b.hello_by) p_->second_drop(p, "it never said hello");
        if (b.greeted && b.pings && b.conn.ok()) {
            if (now - b.heard >= kDead) {
                p_->second_drop(p, "it stopped answering");
            } else if (now - b.heard >= kQuiet && !b.ping_out) {
                p.send(thp::Ping{.id = ++b.ping_id}, 1);
                b.ping_out = true;
            }
        }
        p_->sort(p, now);
    }
    for (Place& p : p_->places)
        if (p.state == ext::PlaceInfo::State::retrying && !p.conn.ok() && now >= p.retry_at) {
            (void)p_->start(p);
            p_->host.relay_changed();
        }
}

// ── an in-place upgrade ─────────────────────────────────────────────────────

std::string Relay::save(std::vector<std::intptr_t>& carry) const {
    SavedRelay s;
    const auto now = Clock::now();
    for (const Place& p : p_->places) {
        SavedPlace sp;
        sp.name = p.name;
        sp.argv = p.argv;
        sp.state = static_cast<std::uint8_t>(p.state);
        sp.detail = p.detail;
        sp.who = p.who;
        sp.instance = p.instance;
#if !MAYAG_OS_WINDOWS
        sp.pid = p.pid;
#endif
        sp.fd = p.conn.native();
        sp.err = p.err;
        sp.unsent = std::string{p.conn.unsent()};
        sp.pending = std::string{p.in.pending()};
        sp.errtail = p.errtail;
        sp.greeted = p.greeted;
        sp.ever_up = p.ever_up;
        sp.tries = p.tries;
        sp.retry_ms = std::chrono::duration_cast<std::chrono::milliseconds>(p.retry_at - now).count();
        for (const RTab& t : p.tabs) {
            // (on the second link: that does not carry over -- the next image asks the first for it, from here)
            const bool second = t.attached && !t.ended && (t.lane == 1 || t.to == 1);
            sp.tabs.push_back(SavedRTab{.local = static_cast<std::uint64_t>(t.local), .remote = t.remote, .k = t.k, .kq = t.kq.str(),
                                        .rat = t.rat, .acked = t.acked, .fresh = t.fresh, .ended = t.ended, .code = t.code,
                                        .cols = t.cols, .rows = t.rows, .title = t.title, .cwd = t.cwd, .program = t.program,
                                        .counted = t.counted, .mine = t.mine, .sent = t.sent, .attached = t.attached && !second, .far_shown = t.far_shown, .far_by = t.far_by,
                                        .thin = t.thin, .parts_thin = second ? false : t.parts_thin, .snap_ack = t.snap_ack, .parts = second ? std::string{} : t.parts,
                                        .again = second});
            if (second) {
                // (the keys sent lately, as far back as they are all here)
                SavedRTab& st = sp.tabs.back();
                std::size_t first = t.recent.size();
                while (first > 0 && (first == t.recent.size() || t.recent[first - 1].at + t.recent[first - 1].bytes.size() == t.recent[first].at)) --first;
                for (std::size_t i = first; i < t.recent.size(); ++i) st.keys += t.recent[i].bytes;
                if (first < t.recent.size()) st.keys_at = t.recent[first].at;
                st.held = t.held;
            }
            if (t.k >= 0) carry.push_back(t.k);
        }
        for (const auto& [req, w] : p.opens) sp.opens.emplace_back(req, (w.link << 32) | w.req);
        sp.next_req = p.next_req;
        sp.ends = p.ends;
        sp.pings = p.pings;
        sp.rtt_ms = p.rtt_ms;
        sp.lost = p.lost;
        sp.yields = p.yields;
        sp.gen = p.gen;
        if (sp.fd >= 0) carry.push_back(sp.fd);
        if (sp.err >= 0) carry.push_back(sp.err);
        s.places.push_back(std::move(sp));
    }
#if !MAYAG_OS_WINDOWS
    for (const Leaving& l : p_->leaving) s.leaving.push_back(l.pid);
    // (a second link's command: its link closes with this image, and the next one sees it out)
    for (const Place& p : p_->places)
        if (p.second.pid > 0) s.leaving.push_back(static_cast<std::int32_t>(p.second.pid));
#endif
    std::string blob;
    toe::thp::wire::put_fields(blob, s);
    return blob;
}

bool Relay::verify(std::string_view blob, std::string* why) {
    const auto s = read_saved(blob, why);
    if (!s) return false;
#if !MAYAG_OS_WINDOWS
    const auto open_fd = [](std::int64_t f) { return f < 0 || ::fcntl(static_cast<int>(f), F_GETFD) >= 0; };
    for (const SavedPlace& p : s->places) {
        if (!open_fd(p.fd) || !open_fd(p.err)) {
            if (why != nullptr) *why = "place " + p.name + "'s link did not carry over";
            return false;
        }
        for (const SavedRTab& t : p.tabs)
            if (!open_fd(t.k)) {
                if (why != nullptr) *why = "place " + p.name + ": a tab's socket did not carry over";
                return false;
            }
    }
#endif
    return true;
}

bool Relay::restore(std::string_view blob, std::string* why) {
    auto s = read_saved(blob, why);
    if (!s) return false;
    const auto now = Clock::now();
    for (SavedPlace& sp : s->places) {
        Place p;
        p.name = std::move(sp.name);
        p.argv = std::move(sp.argv);
        p.state = static_cast<ext::PlaceInfo::State>(std::min<std::uint8_t>(sp.state, 3));
        p.detail = std::move(sp.detail);
        p.who = std::move(sp.who);
        p.instance = std::move(sp.instance);
#if !MAYAG_OS_WINDOWS
        p.pid = sp.pid;
#endif
        if (sp.fd >= 0) {
            (void)ipc::set_inherit(sp.fd, false);
            p.conn = ipc::Conn::resume(sp.fd, std::move(sp.unsent));
        }
        p.in.feed(sp.pending);
        p.err = static_cast<int>(sp.err);
        if (p.err >= 0) (void)ipc::set_inherit(p.err, false);
        p.errtail = std::move(sp.errtail);
        p.greeted = sp.greeted != 0;
        p.ever_up = sp.ever_up != 0;
        p.tries = sp.tries;
        p.retry_at = now + std::chrono::milliseconds(sp.retry_ms);
        p.pings = sp.pings != 0;
        p.rtt_ms = sp.rtt_ms;
        p.lost = sp.lost;
        p.yields = sp.yields != 0;
        p.gen = std::move(sp.gen);
        p.heard = now;
        for (SavedRTab& st : sp.tabs) {
            RTab t;
            t.local = TabId{st.local};
            t.remote = st.remote;
            t.k = static_cast<int>(st.k);
            if (t.k >= 0) (void)ipc::set_inherit(t.k, false);
            t.kq = Queue{std::move(st.kq)};
            t.rat = st.rat;
            t.acked = st.acked;
            t.attached = p.greeted && !st.ended && st.attached != 0;   // still shown on the link that carried over
            t.mine = st.mine != 0 || (st.attached == 2 && t.attached);
            t.far_shown = st.far_shown != 0;
            t.far_by = std::move(st.far_by);
            t.counted = st.counted != 0;
            t.sent = st.sent;
            t.fresh = st.fresh != 0;
            t.thin = st.thin != 0;
            t.parts_thin = st.parts_thin != 0;
            t.snap_ack = st.snap_ack != 0;
            t.parts = std::move(st.parts);
            t.ended = st.ended != 0;
            t.code = st.code;
            t.cols = st.cols;
            t.rows = st.rows;
            t.title = std::move(st.title);
            t.cwd = std::move(st.cwd);
            t.program = std::move(st.program);
            p.tabs.push_back(std::move(t));
        }
        for (const auto& [req, w] : sp.opens)
            p.opens[static_cast<std::uint32_t>(req)] = Place::Pending{w >> 32, static_cast<std::uint32_t>(w & 0xffffffffu), now};
        p.next_req = sp.next_req;
        p.hello_by = now + kHelloWait;
        p.ends = std::move(sp.ends);
        // what this keeper reads is this binary's, not the one that greeted:
        // dev hears it again (and answers with what it can do now)
        if (p.greeted && p.conn.ok()) p.send(Impl::hello());
        p_->places.push_back(std::move(p));
        // tabs the last image had on its second link: on the first, from where
        // they stand -- after a ping, whose answer says the first link has
        // brought all that the last image asked of it for them (RTab::deaf)
        constexpr std::uint64_t kDeafPing = 0x6465'6166'0000'0001ull;
        Place& back = p_->places.back();
        bool pinged = false;
        for (std::size_t i = 0; i < sp.tabs.size() && i < back.tabs.size(); ++i) {
            if (sp.tabs[i].again == 0 || !back.up() || !back.conn.ok() || !back.pings) continue;
            if (!std::exchange(pinged, true)) back.send(toe::thp::Ping{.id = kDeafPing});
            RTab& t = back.tabs[i];
            t.deaf = kDeafPing;
            p_->attach(back, t);
            if (!t.attached) continue;
            // its keys of the last moments may have gone with the second link: its `took` says
            if (!sp.tabs[i].keys.empty()) t.recent.push_back(RTab::Key{.at = sp.tabs[i].keys_at, .bytes = std::move(sp.tabs[i].keys), .when = now});
            t.held = std::move(sp.tabs[i].held);
            Impl::keep_keys(t);
        }
    }
#if !MAYAG_OS_WINDOWS
    for (const std::int32_t pid : s->leaving) p_->leaving.push_back(Leaving{.pid = pid, .since = now});
#endif
    return true;
}

// ── a restart (THP §11): places and their tabs, on disk ─────────────────────────────────────

std::string Relay::save_cold() const {
    SavedRelay s;
    for (const Place& p : p_->places) {
        if (!p.ever_up || p.argv.empty()) continue;   // never reached: nothing to come back to
        SavedPlace sp;
        sp.name = p.name;
        sp.argv = p.argv;
        sp.who = p.who;
        sp.instance = p.instance;
        sp.ever_up = 1;
        sp.ends = p.ends;
        for (const RTab& t : p.tabs) {
            if (t.ended || !t.mine) continue;   // only what a window here had: the rest is listed again when dev is back
            // (not how far it has printed: that is in the tab's own file, beside the
            // screen it goes with -- here it made the index another one with every
            // byte a tab there printed, written and synced again every two seconds)
            sp.tabs.push_back(SavedRTab{.local = static_cast<std::uint64_t>(t.local), .remote = t.remote,
                                        .fresh = 0, .cols = t.cols, .rows = t.rows, .title = t.title, .cwd = t.cwd,
                                        .program = t.program, .mine = 1});
        }
        s.places.push_back(std::move(sp));
    }
    std::string blob;
    toe::thp::wire::put_fields(blob, s);
    return blob;
}

std::uint64_t Relay::upstream_at(TabId tab, std::size_t unread) const {
    const auto [p, t] = p_->find(tab);
    if (t == nullptr) return 0;
    const std::uint64_t w = t->written();
    return w >= unread ? w - unread : 0;
}

std::vector<std::uint64_t> Relay::restore_cold(std::string_view blob, const std::map<std::uint64_t, Cold>& tabs) {
    std::vector<std::uint64_t> took;
    auto s = read_saved(blob, nullptr);
    if (!s) return took;
    const auto now = Clock::now();
    for (SavedPlace& sp : s->places) {
        if (sp.argv.empty() || p_->place(sp.name) != nullptr || p_->places.size() >= kMaxPlaces) continue;
        if (tabs.empty() && sp.ends.empty()) continue;   // nothing to go back for
        Place p;
        p.name = std::move(sp.name);
        p.argv = std::move(sp.argv);
        p.who = std::move(sp.who);
        p.instance = std::move(sp.instance);
        p.ends = std::move(sp.ends);
        p.ever_up = true;   // it was: dropped, and retried at once (then with backoff)
        p.state = ext::PlaceInfo::State::retrying;
        p.detail = "reconnecting";
        p.retry_at = now;
        for (const SavedRTab& st : sp.tabs) {
            const auto c = tabs.find(st.local);
            if (c == tabs.end()) continue;
            RTab t;
            t.local = TabId{st.local};
            t.remote = st.remote;
            t.k = c->second.fd;
            t.rat = c->second.upstream;   // what the screen kept here covers: dev resumes from there
            t.acked = t.rat;
            t.fresh = false;              // a snapshot from dev replaces the screen kept here
            t.mine = true;
            t.cols = st.cols;
            t.rows = st.rows;
            t.title = st.title;
            t.cwd = st.cwd;
            t.program = st.program;
            took.push_back(st.local);
            p.tabs.push_back(std::move(t));
        }
        p_->note("place " + p.name + ": reaching it again, " + std::to_string(p.tabs.size()) + " tabs to resume");
        p_->places.push_back(std::move(p));
    }
    return took;
}

bool Relay::keeps(TabId tab) const {
    const auto [p, t] = p_->find(tab);
    return t != nullptr && t->mine && !t->ended;
}

// ═════════════════════════════════════════════════════════════════════════════
// askpass, the bridge, the recipe

bool is_askpass() {
    const char* a = std::getenv("HAND_ASKPASS");
    return a != nullptr && *a != '\0';
}

int askpass(int argc, char** argv) {
    const char* addr = std::getenv("HAND_ASKPASS");
    const char* place = std::getenv("HAND_ASKPASS_PLACE");
    if (addr == nullptr) return 1;
    const char* quiet = std::getenv("HAND_ASKPASS_QUIET");
    const std::string text = argc > 1 ? argv[1] : "";
    ext::Asking kind = ext::Asking::secret;
    const std::string_view how = std::getenv("SSH_ASKPASS_PROMPT") != nullptr ? std::getenv("SSH_ASKPASS_PROMPT") : "";
    if (how == "confirm") kind = ext::Asking::confirm;
    else if (how == "none") kind = ext::Asking::notice;
    else if (text.find("(yes/no") != std::string::npos) kind = ext::Asking::confirm;   // a new host key: typed "yes"
    // else a secret: what ssh asks through askpass is a password, a
    // passphrase, a PIN or a one-time code -- never shown
    ipc::Conn c = ipc::Conn::connect(addr);
    if (!c.ok()) return 1;
    std::string out = thp::encode(thp::Hello{.who = "hand askpass", .caps = {std::string{ext::kCap}}});
    thp::encode_into(out, ext::Ask{.id = 1, .place = place != nullptr ? place : "", .text = text, .kind = kind,
                                   .quiet = static_cast<std::uint8_t>(quiet != nullptr && *quiet != '\0' ? 1 : 0)});
    if (!c.send_all(out)) return 1;
    // a notice waits too: ssh ends this process when it is done showing it
    thp::Decoder<ext::Down> in;
    std::string buf;
    for (;;) {   // as long as it takes the user: ssh waits too
        while (auto m = in.next())
            if (const auto* a = std::get_if<ext::Answer>(&*m); a && a->id == 1) {
                if (a->cancel != 0) return 1;
                std::fwrite(a->text.data(), 1, a->text.size(), stdout);
                std::fputc('\n', stdout);
                std::fflush(stdout);
                return 0;
            }
        if (in.bad()) return 1;
        buf.clear();
        if (c.read_wait(buf, 60000) < 0) return 1;   // the keeper went: no answer
        in.feed(buf);
    }
}

int bridge(const std::string& address) {
#if MAYAG_OS_WINDOWS
    (void)address;
    std::fputs("hand keep --stdio: not on Windows yet\n", stderr);
    return 1;
#else
    std::signal(SIGPIPE, SIG_IGN);
    if (!ensure(address)) {
        std::fputs("hand keep --stdio: no keeper could be started\n", stderr);
        return 1;
    }
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    if (!c.ok()) {
        std::fputs("hand keep --stdio: the keeper is not answering\n", stderr);
        return 1;
    }
    for (const int fd : {0, 1}) (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    constexpr std::size_t kHigh = 4u << 20;   // what ssh sent that the keeper has not taken, before we stop reading ssh
    // The keeper's bytes not yet in ssh's pipe: little. Every tab of this link
    // goes through here in one line, so what waits here waits in front of every
    // other tab's next byte -- a key's echo behind another tab's flood. The
    // keeper holds what ssh is not ready for (each tab's own, where it can be
    // sent in turn); this is only what one read brought. (It was 4 MB, taken
    // from the front with an erase that moved the rest at every write: the pipe
    // took 64 KB, 4 MB moved, the link ran at 12 MB/s on a LAN and every key
    // in every tab of it came back a third of a second late beside a flood.)
    constexpr std::size_t kDownHigh = 128u << 10;
    std::string down;                          // keeper -> stdout, not yet written: down[at..]
    std::size_t at = 0;
    const auto waiting = [&] { return down.size() - at; };
    /// As much of `down` as ssh's pipe takes now. False: ssh is gone.
    const auto write_down = [&] {
        while (waiting() != 0) {
            const ssize_t n = ::write(1, down.data() + at, waiting());
            if (n > 0) at += static_cast<std::size_t>(n);
            else if (n < 0 && errno == EINTR) continue;
            else if (n < 0 && errno == EAGAIN) break;
            else return false;
        }
        if (at == down.size()) {
            down.clear();
            at = 0;
        } else if (at >= (64u << 10) && at * 2 >= down.size()) {
            down.erase(0, at);
            at = 0;
        }
        return true;
    };
    bool in_open = true;
    std::vector<char> buf(256u << 10);
    for (;;) {
        std::vector<ipc::Wait> ws;
        ws.push_back({in_open && c.queued() < kHigh ? 0 : -1, false});
        ws.push_back({waiting() < kDownHigh ? c.readable() : -1, false});
        ws.push_back({waiting() == 0 ? -1 : 1, true});
        ws.push_back({c.writable(), true});
        std::vector<char> ready;
        ipc::wait_any(ws, -1, ready);
        if (ready[0]) {
            const ssize_t n = ::read(0, buf.data(), buf.size());
            if (n > 0) {
                if (!c.send(std::string_view{buf.data(), static_cast<std::size_t>(n)})) break;
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                in_open = false;   // ssh's side is done: what is queued still goes
            }
        }
        if (ready[1] && c.read(down, kDownHigh) < 0) {
            // the keeper went: say what we have, then go
            while (waiting() != 0) {
                if (!write_down()) break;
                if (waiting() != 0) {
                    std::array<mayag::os::wait_item, 1> w{{{.h = 1, .what = mayag::os::interest::write}}};
                    (void)mayag::os::wait_once(w, 1s);
                }
            }
            return 0;
        }
        if (!write_down()) return 0;   // ssh is gone
        if (ready[3] && !c.flush()) return 0;
        if (!in_open && c.queued() == 0) return 0;   // all of ssh's bytes delivered; the keeper sees us go
    }
    return 0;
#endif
}

std::vector<std::string> ssh_recipe(const std::string& dest, const std::vector<std::string>& ssh_opts) {
    std::vector<std::string> argv{"ssh", "-T", "-o", "ServerAliveInterval=5", "-o", "ServerAliveCountMax=3",
                                  "-o", "ClearAllForwardings=yes", "-o", "ConnectTimeout=15"};
    argv.insert(argv.end(), ssh_opts.begin(), ssh_opts.end());
    argv.push_back(dest);
    argv.emplace_back("--");
    // a login shell for the user's PATH; hand is often in ~/.local/bin, which
    // not every profile adds (a real one did not), so it is added here too.
    // Not there at all: say so in words, not as "exec: hand: not found".
    // HAND_KEEP_THERE=<address>: a keeper of that address there instead of
    // the user's (the live checks: what runs there already is never theirs
    // to take). Only a plain path: it goes inside the quotes below.
    std::string there;
    if (const char* a = std::getenv("HAND_KEEP_THERE"); a != nullptr && *a != '\0' &&
        std::ranges::all_of(std::string_view{a}, [](unsigned char c) { return std::isalnum(c) != 0 || c == '/' || c == '.' || c == '_' || c == '-'; }))
        there = std::string{" --address "} + a;
    argv.emplace_back("sh -lc 'PATH=\"$PATH:$HOME/.local/bin:$HOME/bin\"; "
                      "command -v hand >/dev/null || { echo \"hand is not installed there\" >&2; exit 127; }; "
                      "exec hand keep --stdio" + there + "'");
    return argv;
}

}  // namespace hand::keep

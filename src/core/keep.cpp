// hand::keep — the keeper, a THP host (include/hand/core/keep.hpp).

#include <hand/core/keep.hpp>

#include "keep_disk.hpp"
#include "keep_relay.hpp"
#include "hand/core/kept.hpp"

#include <hand/core/ipc.hpp>
#include <hand/core/keep_watch.hpp>
#include <hand/core/keep_wire.hpp>
#include <hand/core/platform.hpp>
#include <hand/core/proc.hpp>
#include <hand/core/pty.hpp>
#include <hand/core/ring.hpp>
#include <hand/core/text.hpp>

#include <toe/term/pack.hpp>
#include <toe/term/snapshot.hpp>
#include <toe/term/update.hpp>
#include <toe/thp/thp.hpp>

#include <mayag/core/target.hpp>
#include <mayag/core/os.hpp>
#include <mayag/core/sync.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <map>
#include <optional>
#include <random>
#include <string_view>
#include <variant>
#include <vector>

#if !MAYAG_OS_WINDOWS
#include <cerrno>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#if MAYAG_OS_LINUX
#include <sys/mman.h>
#endif
#endif

namespace hand::keep {

namespace {

using namespace toe::thp;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::string_view kPack = "x-toe-pack-1";
constexpr std::string_view kVt = "vt";
constexpr std::size_t kChunk = 64u << 10;        ///< one `out` frame at most
constexpr std::size_t kReadTurn = 256u << 10;    ///< what is read of one tab's program in one turn of the loop: the links are served between
constexpr std::size_t kQueued = 64u << 10;       ///< a link's backlog past its socket before we stop feeding it output (every tab of the link waits behind it)
constexpr std::size_t kLittle = 16u << 10;       ///< a tab with this little to say (an echo, a prompt, a frame of a spinner)...
constexpr std::size_t kLittleRoom = 256u << 10;  ///< ...is sent though that backlog is full, this far past it
constexpr std::size_t kBacklog = 64u << 20;      ///< ...and before we drop it: it stopped reading altogether
constexpr std::uint64_t kWindow = 1u << 20;      ///< §7 default flow window
constexpr std::size_t kNearRows = 200;           ///< a screen sent ahead of its history has this much of it: what a thumb reaches before the rest is there
constexpr std::uint64_t kFold = 1u << 20;        ///< output read into the screen as a tab is opened, at most, not sent after it
constexpr auto kHistoryAfter = 150ms;            ///< a screen's history begins this long after it, at the soonest
constexpr double kMoment = 0.15;                 ///< seconds of what its link carries: a phone further behind than that is taken to where the tab stands
constexpr std::uint64_t kMaxWindow = 16u << 20;  ///< ...and the most a link is taken at its word for (x-hand-window)
constexpr std::size_t kMaxLinks = 256;
constexpr std::size_t kMaxTabs = 1024;
constexpr std::size_t kMaxLayouts = 64;
constexpr std::size_t kMaxLayout = 1u << 20;
constexpr std::size_t kInputCap = 4u << 20;      ///< input queued for a program that is not reading
constexpr std::uint16_t kMaxCols = 2000, kMaxRows = 1000;   ///< a grid a peer may ask for (~48 MB of cells)
constexpr auto kProbe = 1000ms;
constexpr auto kGreet = 5s;                      ///< a link that has not said hello by then is not THP
constexpr auto kGrace = 3s;                      ///< SIGHUP -> SIGKILL; a closed tty -> reported anyway
constexpr auto kYieldWait = 3s;                  ///< a window asked for a tab lets go of it by then, or keeps it
constexpr auto kOwedWait = 250ms;                ///< a link lapped under a screen it never acked is skipped ahead again once it has been heard from this long after
constexpr auto kQuiet = 100ms;                   ///< a tab that printed nothing for this long has stopped for now: a link behind it is brought to where it stands
constexpr auto kSlowTurn = 25ms;                 ///< a turn of the loop this long is said in the log: nothing went to any link meanwhile
// What is on its way to a link over a network (its flight). The window (§7) is
// what a terminal lets a host send ahead of what it has PROCESSED, one number
// for every link there is; what a network takes ahead of what it has CARRIED is
// megabytes whatever it carries (a TCP send buffer, ssh's channel window), and
// every byte of it is in front of the next key's echo. 128 KiB of a window is
// 11 ms of a LAN, a fifth of a second of a megabyte a second (two windows:
// a skip ahead starts the count again with the last one still on its way) and
// seconds of a phone. So the keeper measures: a ping in its stream is a
// mark (the pong says all before it has arrived), marks give what the link
// carries in a second and how long its round trip is, and no more is on its
// way than it carries in the trip and kAhead.
constexpr auto kAhead = 12ms;                    ///< ...a key's echo waits behind this much of a flood, on any link
constexpr auto kSpan = 50ms;                     ///< what a link carries is counted over this long at least (links pass bursts)
constexpr std::uint64_t kFlightMin = 8u << 10;   ///< (a screen is a few KB: never less than one)
constexpr std::uint64_t kFlightStart = 64u << 10;   ///< ...before the link has said what it carries
constexpr std::uint64_t kFlightMax = 4u << 20;      ///< (20 MB/s at 200 ms there and back; a megabyte of it was 5)
constexpr std::uint64_t kMarkLeast = 256;        ///< less than this on its way is not worth a mark (a key's echo)
constexpr std::size_t kMaxMarks = 256;
constexpr auto kTripAge = 10s;                   ///< the round trip is timed again this often, on an empty link: a busy one is let run empty for it
constexpr int kLateBy = 3;                       ///< an answer this many kAhead later than the round trip is late: more stands in the link than was meant to
constexpr auto kLateFor = 100ms;                 ///< ...and every answer late for this long (two round trips at least) says what the link carries now
constexpr auto kLateOff = 10s;                   ///< ...unless less on its way brought them no sooner: they are that late by themselves, for this long
constexpr auto kLinkQuiet = 5s;                  ///< THP §7.1: another computer's link that says nothing this long is pinged...
constexpr auto kLinkDead = 10s;                  ///< ...and one that brings nothing this long after that is dead: its tabs are shown there no more
constexpr auto kMarkLost = 10s;                  ///< a mark not answered by then counts as answered: a link is never left standing for a pong
constexpr auto kReapPoll = 20ms;
#if !MAYAG_OS_WINDOWS
constexpr auto kSettle = 3s;                     ///< a changed binary must sit still this long
constexpr auto kVerify = 10s;                    ///< the new binary's dry run, at most
#endif
constexpr std::uint32_t kStateMagic = 0x504b4e48u;   // "HNKP"
constexpr std::uint32_t kStateFormat = 3;            ///< 2: records length-prefixed (THP `rec`), places; 3: ends in its length and checksum
constexpr std::size_t kMaxQuestions = 16;            ///< ssh's questions waiting for a window at once
constexpr std::size_t kMaxSecrets = 32;              ///< ssh's secrets kept in memory at once (the oldest goes)
constexpr std::size_t kMaxCommand = 1u << 20;        ///< a tab's argv, and its environment, in bytes
constexpr std::size_t kMaxPeeks = 8;                 ///< tabs with a preview screen at once (the one looked at longest ago goes)
constexpr std::size_t kMaxPeek = 1u << 20;           ///< a preview's bytes (a screen is a few KB; pictures on it can be more)
constexpr auto kPeekIdle = 5s;                       ///< a preview nobody asked for in this long is dropped
constexpr std::size_t kMaxPeekWaits = 16;            ///< looks held for a change at once (one more is answered at once)
constexpr auto kPeekHold = 2s;                       ///< ...for this long at most, then `same`
constexpr auto kPeekTick = 16ms;                     ///< ...looked at this often (a handed tab's ring fills without a word to the keeper)
constexpr auto kDiskSoon = 2s;                       ///< THP §6.1: a tab opened, moved or renamed is on disk this soon...
constexpr auto kDiskOutput = 30s;                    ///< ...one that only printed, this often
constexpr auto kDiskChild = 60s;                     ///< a write in a child (disk_fork) not done by then is given up on
constexpr int kSynced = 83;                          ///< what `hand keep --sync` (and that child) exits with when the file is on disk and in its place: no other program's 0

using LinkId = std::uint64_t;

/// SIGUSR2: `hand keep --upgrade` asks. A flag the loop reads (poll wakes
/// with EINTR; at worst the next probe, a second later, sees it).
mayag::Flag g_upgrade_asked;
/// SIGTERM / SIGINT: the session ends, the machine shuts down. Every tab is
/// written to disk (THP §6.1), then the keeper goes.
mayag::Flag g_stop_asked;
#if !MAYAG_OS_WINDOWS
void on_usr2(int) { g_upgrade_asked.raise(); }
void on_term(int) { g_stop_asked.raise(); }
#endif

/// hand's version, as `hand keep` was started (an upgraded image says its own).
std::string g_version;

std::uint16_t clamp_cols(std::uint16_t c) { return c == 0 ? 80 : std::min(c, kMaxCols); }
std::uint16_t clamp_rows(std::uint16_t r) { return r == 0 ? 24 : std::min(r, kMaxRows); }

std::uint64_t unix_now() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                                          std::chrono::system_clock::now().time_since_epoch())
                                          .count());
}

/// `hand keep` tells the desktop of commands that end unseen, unless HAND_KEEP_NOTIFY=0.
bool notify_wanted() {
    const char* v = std::getenv("HAND_KEEP_NOTIFY");
    return v == nullptr || std::string_view{v} != "0";
}
/// `hand keep` reaches a place by a second link while a tab floods, unless HAND_KEEP_SECOND=0.
bool second_wanted() {
    const char* v = std::getenv("HAND_KEEP_SECOND");
    return v == nullptr || std::string_view{v} != "0";
}

/// One tab: a program on a pty, the output it has made, and what covers it.
struct Tab {
    TabId id{};
    std::unique_ptr<Pty> pty;
    bool alive = true;      ///< output may still come
    bool reaped = false;    ///< the exit is known (`code`); the pid is no longer ours to signal
    bool hung_up = false;   ///< ended by `end` (or its link): SIGHUP sent, SIGKILL after kGrace
    bool killed = false;
    bool gave_up = false;   ///< the tty closed but the program did not exit in time: told as ended
    std::optional<Clock::time_point> dying_since;
    std::int32_t code = -1;
    std::uint16_t cols = 80, rows = 24;
    std::uint16_t px_w = 0, px_h = 0;   ///< the grid's pixels, as the window last said (0: not said)
    /// Where its grid last changed: output before it was drawn for another
    /// size, and means what it says only to a screen of that size.
    std::uint64_t sized_at = 0;
    std::uint16_t was_cols = 80, was_rows = 24;   ///< ...that size (the grid before `sized_at`)
    std::string program, title, cwd;
    // output: the shared ring holds [ring.first(), ring.end()); the keeper
    // vouches for [base, end) -- `base` moves only once what leaves is covered
    Ring ring;
    std::uint64_t base = 0;
    // handed off (THP §2.3): this link's window reads the pty and fills the ring
    std::optional<LinkId> handed;
    std::optional<LinkId> wanted;   ///< this link's user asked for it (ext take): its attach may ask the window that has it
    // the checkpoint: the screen at offset `at`, as a pack -- or this
    // keeper's own model of it (made only when uncovered output must leave)
    std::uint64_t at = 0;
    std::string pack;
    std::optional<toe::term::Model> model;
    // a preview of it (ext peek): its screen alone, no history, fed from the ring as it
    // is asked for and dropped when nobody looks any more
    std::optional<toe::term::Model> peek;
    std::uint64_t peek_at = 0;      ///< the offset `peek` covers
    std::uint16_t told_cols = 0, told_rows = 0;   ///< the size of the last screen a look was given (0: none yet)
    Clock::time_point peeked{};
    // ephemeral: ended when the link that opened it goes, unless claimed
    std::optional<LinkId> ephemeral_of;
    std::string inq;   ///< input the pty has not taken yet (never a blocking write)
    std::string place; ///< "": a program here; else the place it runs, relayed (keep_relay.hpp)
    // no window shows it: the shell's marks, so a command that ends is told
    // (keep_watch.hpp) -- for a tab a window here has had (handed): not one
    // this keeper holds for another machine's keeper
    CommandWatch watch;
    bool watching = false;
    Clock::time_point printed{};   ///< when it last printed
    bool was_shown = false;
    // what started it, to start it again after a restart (THP §6.1)
    std::vector<std::string> argv;
    Env env;
    std::uint64_t took = 0;   ///< THP took: input queued for the program since it started (§5.2)
    int mode = -1;            ///< THP mode flags as last told (-1: not known)
    /// §6.1: back from disk after a restart -- its screen, not its program,
    /// which starts again when a window attaches it
    bool restored = false;
    // on disk: what the last write had
    std::uint64_t disk_end = 0;
    std::string disk_sig;     ///< its size, title and folder then: a change is written soon
    std::optional<Clock::time_point> disk_when;
    bool disk_failed = false;   ///< the last write did not take

    [[nodiscard]] std::uint64_t end() const noexcept { return ring.end(); }
    /// The ring from `from`, at most n bytes ("" if it is gone).
    [[nodiscard]] std::string since(std::uint64_t from, std::size_t n) const {
        std::string out;
        (void)ring.copy(from, std::min<std::uint64_t>(end(), from + n), out);
        return out;
    }
    /// What the keeper can still replay from: the window may have lapped `base`.
    [[nodiscard]] std::uint64_t held() const noexcept { return std::max(base, ring.first()); }
    /// How far the keeper's own model has read: past `at` by what was not whole
    /// there. `at` stands where that began -- a pack has no half-read sequence or
    /// character in it, and what continues it reads from its start.
    [[nodiscard]] std::uint64_t read_to() const noexcept { return at + (model ? model->parser.unfinished() : 0); }
    /// Gone for good: links are told `ended` (after the last of the output).
    [[nodiscard]] bool finished() const noexcept { return !alive && (reaped || gave_up); }
    [[nodiscard]] pid_t pid() const noexcept { return pty && !reaped && place.empty() ? pty->pid() : -1; }
};

/// A tab as one link shows it.
struct Shown {
    TabId tab{};
    std::uint64_t sent = 0;    ///< the next offset this link gets
    std::uint64_t acked = 0;   ///< what it has processed
    bool handed = false;       ///< it reads the pty itself: nothing to send
    bool packs = false;        ///< it reads x-toe-pack-1 snapshots (else `vt`)
    bool resync = false;       ///< it fell too far behind: a fresh snapshot, then on from there (§7)
    /// Where its stream last started (the offset it resumed from, a snapshot's
    /// `at`), until it acks that far: no skip ahead before then (§7) -- a link
    /// that stops reading is owed one snapshot and one window, not one after
    /// another for as long as the program prints.
    std::uint64_t owed = kNothing;
    Clock::time_point owed_since{};   ///< when that screen was begun
    /// Its last snapshot was the screen alone (it was skipped ahead, and a
    /// screen with its history is megabytes): the whole follows once it has
    /// caught up.
    bool thin = false;
    /// A snapshot on its way in parts (the link lists x-hand-parts): `gone` of
    /// its data has been sent. The tab's output goes on after the last of it.
    std::optional<Snapshot> going;
    std::size_t gone = 0;
    bool begun = false;
    /// `going` is the history behind a screen this link has (kBehindCap): the
    /// tab's output does not wait for it.
    bool behind = false;
};

struct Link {
    LinkId id = 0;
    ipc::Conn conn;
    Decoder<ext::Up> in;
    bool greeted = false;
    bool closed = false;
    bool quiet = false;   ///< a handoff link: told only what it asks (nobody reads it between asks)
    bool places = false;  ///< it lists x-hand-place: told about places
    bool prompts = false; ///< it lists x-hand-prompt: it answers ssh's questions
    bool yields = false;  ///< it lists x-hand-yield: a window that lets go of a tab wanted elsewhere
    bool held = false;    ///< it lists x-hand-held: the tabs it holds can be asked for (its window hears yield)
    bool lent = false;    ///< it lists x-hand-lent: told which tabs only another computer shows, and which
    bool local = false;   ///< it lists handoff: a window of this computer (a pty is handed to no other)
    bool parts = false;   ///< it lists x-hand-parts: a snapshot goes to it in parts, and a skip ahead is the screen alone
    bool behind = false;  ///< ...and x-hand-behind: a tab's screen comes first, and its history while the tab goes on
    bool early = false;   ///< ...and x-hand-first: a keeper elsewhere, and its screen comes first too
    /// A phone, of any age: it takes parts and is no keeper. One that does not list
    /// x-hand-behind is given the screen, then the whole in its place.
    [[nodiscard]] bool phone() const noexcept { return parts && !lent; }
    /// It answers ping and is no window of this computer: a network is in
    /// between, and what is on its way is held to what that carries (kAhead).
    bool paced = false;
    struct Mark {
        std::uint64_t id = 0;
        std::uint64_t put = 0;     ///< what was sent up to it
        Clock::time_point at{};    ///< when
        bool alone = false;        ///< nothing was on its way: its answer times the round trip
    };
    struct Seen {
        Clock::time_point at{};
        std::uint64_t got = 0;     ///< that much had arrived then
    };
    std::uint64_t put = 0;        ///< bytes given to its socket, ever
    std::uint64_t got = 0;        ///< ...of which it has answered for (the last mark's pong)
    std::uint64_t marked = 0;     ///< `put` at the last mark
    std::uint64_t slack_at = 0;   ///< `put` when it last stood (all but) empty with room to spare: we had no more for it
    std::vector<Mark> marks;      ///< sent, not answered (few)
    std::vector<Seen> seen;       ///< what had arrived when, since it last stood empty: the last span of it
    std::uint64_t mark_id = static_cast<std::uint64_t>(Clock::now().time_since_epoch().count());   ///< (an image before this one may still be owed pongs)
    std::array<double, 8> rates{};    ///< what it carried, bytes a second: the most in each of the last spans
    std::size_t rate_n = 0;
    Clock::time_point rate_at{};      ///< when the span now counted began
    std::array<double, 3> trips{};    ///< its round trip, seconds, as the last lone marks said
    std::size_t trip_n = 0;
    Clock::time_point trip_at{};      ///< when it was last timed
    std::uint64_t most = kFlightStart;   ///< what may be on its way at once
    /// How much it carries is still being found: what may be on its way
    /// doubles from one span to the next, until three spans running say no
    /// more than the one before. What may be on its way is what arrived in a
    /// span, stretched by kAhead over the round trip: on a near link that
    /// alone is more than double and nothing is added; on a far one it is a
    /// twentieth, and not at all once a turn of the loop costs as much --
    /// there up to twice goes. After
    /// that a quarter more goes every eighth span, and if that arrives too, it
    /// is found again; and anew after a second with nothing on its way.
    bool rising = true;
    std::uint8_t flat = 0;            ///< spans running that said no more
    double judged = 0.0;              ///< what it was taken to carry when that was last asked...
    Clock::time_point judged_at{};    ///< ...a span ago, or less
    Clock::time_point empty_at = Clock::now();   ///< since when nothing is on its way
    bool known = false;               ///< a span it was full for has said what it carries (till then: at least kFlightStart)
    bool emptying = false;            ///< its round trip wants timing again: nothing more of a flood until what is on its way has arrived
    Clock::time_point emptying_since{};
    /// Since when every answer has come late (kLateBy), and what had arrived
    /// by then. What a link is taken to carry is the most any of its last
    /// spans said, and that is right for a link that passes bursts and wrong
    /// for one that has come to carry less: a TCP stream after a lost packet
    /// (its sender halves what it sends), an ssh that compresses, when what is
    /// printed turns from lines all alike to lines that differ. Then what is on
    /// its way is the round trip's worth of a link that is no more, every key's
    /// echo is behind all of it, and the spans go on saying so for as long as
    /// one of the old ones is remembered -- over a real ssh, 30 ms each way,
    /// one packet in 200 lost: a key's echo beside a flood after 133 to 259 ms
    /// at the median, where the round trip is 60. Answers that
    /// are all late say it at once: more stands in the link than was meant to.
    /// What arrived while they were is what the link carries now -- if it was
    /// kept full all that while: a link we had no more for says the least it
    /// carries, as ever.
    ///
    /// Or the answers are late whatever stands in the link: the machine that
    /// gives them has no processor to spare, or this one. Then less on its way
    /// is a link that stands empty for longer, which arrives as less again,
    /// and so on down (hand built with a thread sanitizer: a link of 1 MB/s
    /// brought 0.50). So the forgetting is tried: if the answers to marks sent
    /// since are all late still, with less on its way, it was not what stood in
    /// the link, what was forgotten is remembered again, and for kLateOff an
    /// answer is late only by more than they were. (An answer in time ends the
    /// trial the other way: what was forgotten stays so. Not "less late than
    /// before": the least of many answers is less than the least of few, and a
    /// trial that could pass on that can pass, and be made again, on a machine
    /// where every answer is late.) And if a trial fails again in
    /// that time (answers late by anything, a moment apart), none is made for
    /// as long: each is a third of a second with less on its way for nothing.
    std::optional<Clock::time_point> late_since;
    std::uint64_t late_got = 0, late_put = 0;
    double late_least = 0.0;          ///< the least any answer was late by, since late_since: seconds (of marks sent since `tried`, if any)
    struct Tried {
        std::array<double, 8> rates{};   ///< what the spans said before
        Clock::time_point at{};          ///< when: marks sent before it were answered behind what was on its way then
    };
    std::optional<Tried> tried;       ///< forgotten a while ago, and the answers have been late ever since
    double late_anyway = 0.0;         ///< how late answers come whatever is on its way (a trial said): seconds...
    Clock::time_point late_anyway_until{};   ///< ...taken so until then
    Clock::time_point late_off{};     ///< nothing is tried before this
    std::uint64_t noted = 0;          ///< `most` as the log last said it
    Clock::time_point noted_at{};
    Clock::time_point traced_at{};    ///< (HAND_LINK_TRACE)
    Clock::time_point heard = Clock::now();   ///< when it last said anything
    Clock::time_point asked{};                ///< ...and when it was asked to, having been quiet (kLinkQuiet)
    std::string from;     ///< its hello's place: the computer it comes from, as it names itself ("": a window here)
    std::string who;
    std::uint64_t window = kWindow;
    std::vector<Shown> shown;
    Clock::time_point born = Clock::now();
    const char* why = nullptr;   ///< what closed it (for the log)

    [[nodiscard]] Shown* showing(TabId t) {
        for (Shown& s : shown)
            if (s.tab == t) return &s;
        return nullptr;
    }
    template <Message M>
    void send(const M& m) {
        if (closed) return;
        const std::string frame = encode(m);
        if (paced && put == got) {   // (nothing was on its way: what it carries is counted from here)
            const auto now = Clock::now();
            // ...if it stood empty for a moment. A flood held to little on its way
            // (`most`) empties a near link between one mark and the next: counted
            // anew every time, no span of it was ever a span long, nothing said what
            // the link carries, and whatever had `most` that low kept it there (one
            // pong late by 50 ms on an idle link, under a listing: "it carries 0
            // KB/s: 8 KB on its way at most", and a flood at 7 MB/s for the rest of
            // that link's life where the LAN carries 11.5).
            if (seen.empty() || now - empty_at >= kSpan) seen.assign(1, Seen{now, got});
            if (now - empty_at >= 1s) {
                rising = true;
                flat = 0;
            }
        }
        put += frame.size();
        if (!conn.send(frame)) close("its socket broke");
        else if (conn.queued() > kBacklog) close("it stopped reading");
    }
    /// More may be put on its way (a flood's next frame, a screen's next part).
    [[nodiscard]] bool room() const noexcept { return !paced || (put - got < most && !emptying); }
    /// ...and a little goes though it is full (a key's echo, a prompt, a frame of
    /// a spinner): kLittle past `most`, all told. (A tab has little to say in a
    /// turn whenever its program prints a few KB at a time, and all of that went
    /// past a full link, turn after turn, until the tab's window was full: 128
    /// KiB once, and with the window a relay now gives, the megabyte a link of
    /// 100 KB/s takes ahead -- beside 4 KB printed every 10 ms, two of twelve
    /// keys' echoes not there in 8 s and a third after 2.8.)
    [[nodiscard]] bool room_for_little() const noexcept { return !paced || put - got < most + kLittle; }
    /// How much goes between one mark and the next: a quarter of kAhead's
    /// worth, the link kept from three quarters of kAhead standing in it up to
    /// all of it. Each mark's answer lets that much more go, so the link is
    /// never empty and never has more than the trip's worth and kAhead on its
    /// way. (It was one mark after a turn's whole burst, and the next burst
    /// waited for its answer: on a far link nothing was on its way for a round
    /// trip in every burst -- a link of 2 MB/s, 40 ms each way, carried 1.2 of a
    /// flood, and was taken to carry that. By a quarter of what may be on its
    /// way instead, a far link's quarter is a quarter of its round trip in
    /// front of a key. And with three quarters of kAhead between marks, a
    /// quarter standing: the answers of a link full the other way -- Wi-Fi --
    /// come later than that lasts, and a LAN that carries 11.6 MB/s was empty a
    /// third of the time and taken to carry 7.5.)
    /// Where `most` is more than the link carries in all that (the least there
    /// may be, on a link of 100 KB/s), the rest goes between marks too -- once
    /// the link is known. Until a span has said what it carries, `most` is
    /// kFlightStart at least, and on a slow link nearly all of that was
    /// "the rest": one mark in 62 KiB, an answer every 0.6 s of a link of 100
    /// KB/s, and the link not known for as long as it took a program that
    /// prints a little more than it carries to fill those 64 KiB -- four
    /// seconds with up to 80 KB in front of a key (0.8 s of that link; a key's
    /// echo after 420 ms at the median on a machine where the program printed
    /// 120 KB/s). A mark every kFlightMin until then.
    [[nodiscard]] std::uint64_t quantum() const noexcept {
        const double r = rate();
        const std::uint64_t unknown = known ? ~std::uint64_t{0} : kFlightMin;
        if (r <= 0.0) return std::min(std::max<std::uint64_t>(most / 4, 2048), unknown);
        const double keep = r * (trip() + std::chrono::duration<double>(kAhead).count() * 3 / 4);
        return std::min(std::clamp<std::uint64_t>(static_cast<double>(most) > keep ? most - static_cast<std::uint64_t>(keep) : 0, 2048, std::max<std::uint64_t>(most, 2048)), unknown);
    }
    /// One frame of a flood or a screen: what goes between two marks, at most,
    /// and no more than there is room for (a frame over is that much more in
    /// front of a key).
    [[nodiscard]] std::size_t chunk() const noexcept {
        if (!paced) return kChunk;
        const std::uint64_t on = put - got;
        return static_cast<std::size_t>(std::min<std::uint64_t>({quantum(), kChunk, std::max<std::uint64_t>(most > on ? most - on : 0, 1024)}));
    }
    [[nodiscard]] bool stale(Clock::time_point now) const noexcept { return now - trip_at >= kTripAge; }
    /// A mark in the stream, here (`alone`: with nothing on its way before it).
    void mark(bool alone) {
        if (closed || marks.size() >= kMaxMarks) return;
        send(Ping{.id = ++mark_id});
        const auto now = Clock::now();
        marks.push_back(Mark{.id = mark_id, .put = put, .at = now, .alone = alone});
        marked = put;
        if (alone) {   // (asked: not again until it is this old)
            trip_at = now;
            emptying = false;
        }
    }
    /// A mark for each quantum, as it goes.
    void between() {
        if (paced && put - marked >= quantum()) mark(false);
    }
    /// Its answer to a mark: that much has arrived, and when.
    void answered(std::uint64_t mark_no) {
        const auto it = std::ranges::find(marks, mark_no, &Mark::id);
        if (it == marks.end()) return;
        const Mark m = *it;
        marks.erase(marks.begin(), it + 1);
        const auto now = Clock::now();
        got = std::max(got, m.put);
        if (got == put) empty_at = now;
        if (m.alone) {
            trips[trip_n++ % trips.size()] = std::chrono::duration<double>(now - m.at).count();
            trip_at = now;
        }
        // Late, and so has every answer been for a while (late_since): it carries
        // what arrived meanwhile, and no more -- the spans that said more are
        // forgotten. (One late answer, or a burst of them, is a packet lost and
        // sent again: the marks sent after it are answered in time.)
        const double late_by = std::chrono::duration<double>(now - m.at).count() - trip();
        if (!m.alone && trip() > 0.0 && now >= late_off && late_by > kLateBy * std::chrono::duration<double>(kAhead).count() + (now < late_anyway_until ? late_anyway : 0.0)) {
            const auto trips_long = [&](int n) { return n * std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(trip())); };
            const auto again = [&] {
                late_since = now;
                late_got = got;
                late_put = put;
                if (!tried) late_least = 1e9;
            };
            if (!tried || m.at >= tried->at) late_least = std::min(late_least, late_by);
            if (!late_since) {
                again();
            } else if (slack_at > late_put) {   // (we had no more for it: nothing was tried, and nothing is said)
                tried.reset();
                again();
            } else if (const auto span = now - *late_since; span >= kLateFor && span >= trips_long(2)) {
                const double now_carries = static_cast<double>(got - late_got) / std::chrono::duration<double>(span).count();
                // (tried: judged by marks sent since, late for three times as long -- two
                // packets lost one behind the other are answers late for a while too)
                const bool judged_yet = tried && late_least < 1e9 && now - tried->at >= 3 * kLateFor && now - tried->at >= trips_long(4);
                if (tried && !judged_yet) {
                    again();
                } else if (tried) {
                    rates = tried->rates;
                    judged = rate();
                    if (now < late_anyway_until) late_off = now + kLateOff;
                    late_anyway = late_least;
                    late_anyway_until = now + kLateOff;
                    tried.reset();
                    late_since.reset();
                } else {
                    if (now_carries > 0.0 && now_carries < rate()) {
                        tried = Tried{.rates = rates, .at = now};
                        for (double& r : rates) r = std::min(r, now_carries);
                        judged = now_carries;
                        rising = false;
                        flat = 0;
                        late_least = 1e9;
                    }
                    again();
                }
            }
        } else if (!m.alone) {
            late_since.reset();
            tried.reset();
        }
        // What it carries: what arrived over a span of it, a round trip or
        // kSpan at least. One mark to the next says nothing: a link passes a
        // burst at once and then nothing for as long (a token bucket, a radio's
        // aggregate, 20 ms of the link in our own slow-link) -- twenty times what
        // it carries, or none of it.
        const auto span = std::max<Clock::duration>(kSpan, std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(trip())));
        std::size_t first = seen.size();
        for (std::size_t i = 0; i < seen.size() && now - seen[i].at >= span; ++i) first = i;   // (the last that is a span old)
        if (first != seen.size()) {
            seen.erase(seen.begin(), seen.begin() + static_cast<std::ptrdiff_t>(first));
            if (const Seen& s = seen.front(); got > s.got) {
                const double r = static_cast<double>(got - s.got) / std::chrono::duration<double>(now - s.at).count();
                const auto before = [&] {   // the most the spans before this one said
                    double most_before = 0.0;
                    for (std::size_t i = 0; i < rates.size(); ++i)
                        if (i != rate_n % rates.size()) most_before = std::max(most_before, rates[i]);
                    return most_before;
                };
                // (a span it stood empty in says the least it carries: it may raise
                // what we take it to carry, and lowers nothing)
                if (const bool slack = slack_at > s.got; !slack) {
                    known = true;
                    if (now - rate_at >= span) {
                        rate_at = now;
                        rates[++rate_n % rates.size()] = 0.0;
                    }
                    double& top = rates[rate_n % rates.size()];
                    top = std::max(top, r);
                    if (!rising && r > before() * 1.1) {
                        rising = true;
                        flat = 0;
                    }
                } else if (r > rate()) {
                    rates[rate_n % rates.size()] = r;
                }
                if (now - judged_at >= span) {   // once a span, full or not: does it still say more?
                    judged_at = now;
                    const double top = rate();
                    if (top > judged * 1.1) flat = 0;
                    else if (++flat >= 3) rising = false;
                    judged = top;
                }
            }
        }
        if (seen.empty() || now - seen.back().at >= span / 8) seen.push_back(Seen{now, got});
        if (const double r = rate(); r > 0.0) {
            const double ahead = std::chrono::duration<double>(kAhead).count(), far = trip();
            const double more = rising ? std::clamp(2.0 * far / (far + ahead), 1.0, 2.0) : rate_n % 8 == 0 ? 1.25 : 1.0;
            most = std::clamp(static_cast<std::uint64_t>(r * (far + ahead) * more), known ? kFlightMin : kFlightStart, kFlightMax);
        }
    }
    /// A mark never answered (the other end slept, the network was gone for a
    /// while): what was sent before it counts as arrived, and the wait says
    /// nothing of what the link carries or how far it is -- counted as a span,
    /// ten seconds of nothing were a link of 0 KB/s with a round trip of ten.
    void lost() {
        if (marks.empty()) return;
        got = std::max(got, marks.front().put);
        marks.erase(marks.begin());
        if (got == put) empty_at = Clock::now();
        seen.clear();
        late_since.reset();
        tried.reset();
    }
    [[nodiscard]] double rate() const noexcept { return *std::ranges::max_element(rates); }
    [[nodiscard]] double trip() const noexcept {
        double t = 0.0;
        for (std::size_t i = 0; i < std::min(trip_n, trips.size()); ++i) t = i == 0 ? trips[i] : std::min(t, trips[i]);
        return t;
    }
    void close(const char* w) {
        if (!closed) why = w;
        closed = true;
    }
};

// ── the state an upgrade carries through exec ─────────────────────────────
// THP's own codec (wire::put / wire::Reader): fields in order, a missing
// tail reads as defaults, so a newer binary reads an older state as it is.

struct SavedShown {
    std::uint64_t tab = 0, sent = 0, acked = 0;
    std::uint8_t handed = 0, packs = 0, resync = 0, thin = 0;
    auto fields(this auto& s) { return std::tie(s.tab, s.sent, s.acked, s.handed, s.packs, s.resync, s.thin); }
};
struct SavedLink {
    std::uint64_t id = 0;
    std::int64_t fd = -1;
    std::string unsent, pending, who;
    std::uint8_t greeted = 0, quiet = 0;
    std::uint64_t window = kWindow;
    std::vector<SavedShown> shown;
    std::uint8_t places = 0, prompts = 0, yields = 0;
    std::uint8_t held = 0, lent = 0;
    std::string from;
    std::uint8_t local = 0, parts = 0, paced = 0, behind = 0, first = 0;
    auto fields(this auto& s) {
        return std::tie(s.id, s.fd, s.unsent, s.pending, s.who, s.greeted, s.quiet, s.window, s.shown, s.places, s.prompts, s.yields,
                        s.held, s.lent, s.from, s.local, s.parts, s.paced, s.behind, s.first);
    }
};
struct SavedTab {
    std::uint64_t id = 0;
    std::int64_t pty_fd = -1;
    std::int32_t pid = -1;   ///< -1 once reaped: never signalled again
    std::uint8_t alive = 1, reaped = 0, hung_up = 0, killed = 0, gave_up = 0;
    std::int64_t dying_ms = -1;   ///< how long it has been dying (-1: it is not)
    std::int32_t code = -1;
    std::uint16_t cols = 80, rows = 24;
    std::string program, title, cwd;
    std::int64_t ring_fd = -1;
    std::uint64_t base = 0, handed = 0, at = 0, ephemeral_of = 0;
    std::string pack, inq;
    std::string place;
    std::vector<std::string> argv;
    Env env;
    std::uint64_t took = 0;
    std::uint8_t restored = 0;
    auto fields(this auto& s) {
        return std::tie(s.id, s.pty_fd, s.pid, s.alive, s.reaped, s.hung_up, s.killed, s.gave_up, s.dying_ms, s.code,
                        s.cols, s.rows, s.program, s.title, s.cwd, s.ring_fd, s.base, s.handed, s.at, s.ephemeral_of,
                        s.pack, s.inq, s.place, s.argv, s.env, s.took, s.restored);
    }
};
struct SavedLayout {
    std::string who, data;
    auto fields(this auto& s) { return std::tie(s.who, s.data); }
};
struct Saved {
    std::uint32_t magic = 0, format = 0;
    std::string address, place, who, exe, log;
    std::uint64_t ring = 0;
    std::int32_t linger_ms = 0;
    std::uint8_t auto_upgrade = 0;
    std::int64_t listen_fd = -1, lock_fd = -1;
    std::string listen_path;
    std::uint64_t next_tab = 1, next_link = 1, generation = 1, since = 0;
    std::vector<SavedTab> tabs;
    std::vector<SavedLink> links;
    std::vector<SavedLayout> layouts;
    std::vector<std::int32_t> graves;
    std::string relay;   ///< the places (Relay::save)
    std::string instance;
    std::string disk;    ///< Options::disk
    std::uint8_t one_link = 0;   ///< Options::second, off (`hand keep --one-link`)
    auto fields(this auto& s) {
        return std::tie(s.magic, s.format, s.address, s.place, s.who, s.exe, s.log, s.ring, s.linger_ms, s.auto_upgrade,
                        s.listen_fd, s.lock_fd, s.listen_path, s.next_tab, s.next_link, s.generation, s.since, s.tabs,
                        s.links, s.layouts, s.graves, s.relay, s.instance, s.disk, s.one_link);
    }
};

/// Read the whole of a state fd (from offset 0) and decode it.
std::optional<Saved> load_state(int fd, std::string* why) {
#if MAYAG_OS_WINDOWS
    (void)fd;
    if (why != nullptr) *why = "not on Windows";
    return std::nullopt;
#else
    std::string blob;
    char buf[65536];
    for (off_t at = 0;;) {
        const ssize_t n = ::pread(fd, buf, sizeof buf, at);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            if (why != nullptr) *why = std::string{"the state could not be read: "} + std::strerror(errno);
            return std::nullopt;
        }
        if (n == 0) break;
        blob.append(buf, static_cast<std::size_t>(n));
        at += n;
    }
    std::string_view body{blob};
    std::uint32_t magic = 0, format = 0;
    wire::Reader head{body};
    head.get(magic);
    head.get(format);
    // a shorter state (an older image's) reads its missing tail as defaults:
    // only the magic says whether this is a state at all
    if (magic != kStateMagic) {
        if (why != nullptr) *why = "not a keeper's state";
        return std::nullopt;
    }
    if (format > kStateFormat) {
        if (why != nullptr) *why = "a newer keeper's state (format " + std::to_string(format) + ")";
        return std::nullopt;
    }
    if (format < 2) {   // records were not length-prefixed then: not readable field by field
        if (why != nullptr) *why = "an older keeper's state (format " + std::to_string(format) + "): it upgrades once its tabs are closed";
        return std::nullopt;
    }
    // Since format 3 a state ends in its length and checksum (disk::seal):
    // one cut short or damaged would resume as a shorter state. Format 2 (a
    // running older keeper's) has no end and is taken as it is -- unless it
    // has one all the same: a newer state with a damaged header.
    const disk::End end = disk::end_of(body);
    if (format >= 3 ? end != disk::End::whole : end != disk::End::none) {
        if (why != nullptr) *why = "the state is cut short or damaged";
        return std::nullopt;
    }
    // the fields only: a state with fewer of them must not read its end as more
    if (end == disk::End::whole) body.remove_suffix(disk::kEndSize);
    Saved s;
    wire::Reader r{body};
    r.get_fields(s);
    return s;
#endif
}

#if !MAYAG_OS_WINDOWS
/// A changed binary: what it was when this image started, to compare.
struct Stamp {
    std::uint64_t dev = 0, ino = 0, size = 0;
    std::int64_t mtime_ns = 0;
    bool ok = false;
    friend bool operator==(const Stamp&, const Stamp&) = default;
};
Stamp stamp(const std::string& path) {
    struct stat st{};
    if (path.empty() || ::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & S_IXUSR) == 0) return {};
#if MAYAG_OS_APPLE
    const auto& m = st.st_mtimespec;
#else
    const auto& m = st.st_mtim;
#endif
    return Stamp{static_cast<std::uint64_t>(st.st_dev), static_cast<std::uint64_t>(st.st_ino), static_cast<std::uint64_t>(st.st_size),
                 static_cast<std::int64_t>(m.tv_sec) * 1'000'000'000 + m.tv_nsec, true};
}
#endif

}  // namespace

struct Keeper::Impl final : Relay::Host {
    Options opt;
    ipc::Listener listener;
    std::vector<Link> links;
    std::vector<Tab> tabs;
    std::unique_ptr<Relay> relay;                  ///< the places this keeper reaches (keep_relay.hpp)
    /// ssh's questions (askpass), waiting for a window to answer
    struct Question {
        std::uint32_t id = 0;     ///< ours, in `prompt`/`answer` to windows
        LinkId asker = 0;         ///< askpass's link
        std::uint32_t ask = 0;    ///< its id for it
        ext::Prompt prompt;
    };
    std::vector<Question> questions;
    std::uint32_t next_question = 1;
    /// A password or a passphrase the user gave ssh, for this keeper's life: in
    /// memory only (not in an upgrade's state, not on disk), so a link that drops
    /// is made again without asking. One that did not let ssh in is forgotten.
    struct Secret {
        std::string place, asks;   ///< the place, and ssh's words for it (whose password, which key)
        std::string text;
        std::uint64_t run = 0;     ///< the run of the place's command it was last given to
        bool proven = false;       ///< a run it was given to came up
        bool pending = false;      ///< `run` has neither come up nor ended yet
    };
    std::vector<Secret> secrets;
    /// A look (ext peek, wait) held until its tab's screen changes.
    struct PeekWait {
        LinkId link = 0;
        std::uint32_t req = 0;
        TabId tab{};
        std::uint64_t have = 0;
        std::uint16_t cols = 0, rows = 0;
        Clock::time_point by{};
    };
    std::vector<PeekWait> peek_waits;
    /// An attach waiting for the window that has the tab to let go (yield)
    struct Waiting {
        LinkId link = 0;
        Attach attach;
        Clock::time_point by{};
    };
    std::vector<Waiting> waiting;
    std::vector<ext::OpenTab> lent_told;   ///< what the windows were last told is out (ext lent)
    std::map<std::string, std::string> layouts;   ///< by the terminal's `who`
    std::vector<pid_t> graves;                     ///< programs of tabs gone, not yet reaped
    std::uint64_t next_tab = 1;
    LinkId next_link = 1;
    std::uint64_t generation = 1;
    std::uint64_t since = unix_now();
    /// THP `instance`: this run's name, random, kept across upgrades in place
    /// (a reboot, or a keeper that exited and was started again, is a new one)
    std::string instance = [] {
        std::random_device rd;
        char b[33];
        std::snprintf(b, sizeof b, "%08x%08x%08x%08x", rd(), rd(), rd(), rd());
        return std::string{b};
    }();
    Clock::time_point idle_since = Clock::now();
    Clock::time_point probe_at = Clock::now() + kProbe;
    Clock::time_point looked_at{};   ///< when pump last began on the links: what came due after that has not been seen to
    bool titled = false;   ///< a tab was named since the last listing (ext named)
    bool busy = false;     ///< pump has more to do without anything arriving (a ring being read up to its end, for a screen): the next turn does not wait
    Clock::time_point slow_said{};   ///< when a slow turn was last said in the log
    unsigned slow_turns = 0;         ///< ...and how many there were since
    Clock::duration slow_msg{};      ///< this turn: the longest any one message of a link took to serve...
    unsigned slow_type = 0;          ///< ...and which (its THP type)
    std::vector<std::pair<std::uint64_t, std::uint32_t>> pump_order;   ///< pump's scratch: what each shown tab has to send, and which
    std::string scratch;
    std::FILE* log = nullptr;
    std::string refused;   ///< the last upgrade this keeper refused, and why
#if !MAYAG_OS_WINDOWS
    Stamp exe_stamp;       ///< the binary as it was when this image started
    Stamp exe_failed;      ///< ...a version of it that could not take over (not retried)
    Stamp exe_seen;        ///< ...what it was at the last look, while it changes
    std::optional<Clock::time_point> exe_changed;
#endif
    // THP §6.1: what is on disk (keep_disk.hpp)
    std::string disk_index;                       ///< what it said last (written again only when it changes)
    std::optional<Clock::time_point> disk_index_when;
    Clock::time_point disk_at = Clock::now();     ///< the next look
#if !MAYAG_OS_WINDOWS
    /// A write to disk under way in a child (disk_fork): one at a time.
    struct DiskJob {
        pid_t pid = -1;
        std::optional<TabId> tab;   ///< a tab's file (else the index)
        std::uint64_t upto = 0;     ///< ...as far as this
        std::string said;           ///< ...at this size, title and program (the index: what it says)
        Clock::time_point began{};
    };
    std::optional<DiskJob> disk_job;
#endif

    explicit Impl(Options o) : opt(std::move(o)) {
        if (opt.address.empty()) opt.address = ipc::keep_address();
        listener = ipc::Listener::listen(opt.address);
        start();
        // the folder is this keeper's only once it holds the address: a
        // second keeper that stands down must not read (or clear) it
        if (listener.ok()) bring_back();
        else opt.disk.clear();
    }

    /// From an upgrade's state: everything the last image had, in this one.
    explicit Impl(Saved&& s) {
        opt.address = std::move(s.address);
        opt.place = std::move(s.place);
        if (opt.place == "this computer") opt.place.clear();   // (what one up to 0.6.11 called itself)
        opt.who = g_version.empty() ? std::move(s.who) : "hand " + g_version;   // the binary serving now
        opt.exe = std::move(s.exe);
        opt.log = std::move(s.log);
        opt.ring = static_cast<std::size_t>(s.ring);
        opt.linger_ms = s.linger_ms;
        opt.auto_upgrade = s.auto_upgrade != 0;
        opt.notify = notify_wanted();   // (a keeper that upgrades is `hand keep`'s)
        opt.second = s.one_link == 0 && second_wanted();
        opt.alone = true;               // (and a process of its own)
        // "-": kept nowhere; "": an image from before disks -- this user's keeper keeps them now
        if (s.disk == "-") opt.disk.clear();
        else if (!s.disk.empty()) opt.disk = std::move(s.disk);
        else if (const char* v = std::getenv("HAND_KEEP_DISK"); v == nullptr || std::string_view{v} != "0")
            opt.disk = disk::folder_for(opt.address, ipc::keep_address());
        listener = ipc::Listener::resume(s.listen_fd, s.lock_fd, std::move(s.listen_path));
        next_tab = s.next_tab;
        next_link = s.next_link;
        generation = s.generation + 1;
        since = s.since;
        if (!s.instance.empty()) instance = std::move(s.instance);
        const auto now = Clock::now();
        for (SavedTab& st : s.tabs) {
            Tab t;
            t.id = TabId{st.id};
            if (st.pty_fd >= 0)
                t.pty = std::make_unique<Pty>(PtyAdopt{.handles = {static_cast<std::intptr_t>(st.pty_fd)},
                                                       .pid = st.reaped ? -1 : static_cast<pid_t>(st.pid), .kept = -1});
            t.alive = st.alive != 0;
            t.reaped = st.reaped != 0;
            t.hung_up = st.hung_up != 0;
            t.killed = st.killed != 0;
            t.gave_up = st.gave_up != 0;
            if (st.dying_ms >= 0) t.dying_since = now - std::chrono::milliseconds(st.dying_ms);
            t.code = st.code;
            t.cols = clamp_cols(st.cols);
            t.rows = clamp_rows(st.rows);
            t.program = std::move(st.program);
            t.title = std::move(st.title);
            t.cwd = std::move(st.cwd);
            if (st.ring_fd >= 0) {
                t.ring = Ring::adopt(st.ring_fd);
                (void)ipc::set_inherit(st.ring_fd, false);
            }
            t.base = st.base;
            t.sized_at = t.end();   // (not carried: nobody resumes from before this binary)
            t.was_cols = t.cols;
            t.was_rows = t.rows;
            if (st.handed != 0) t.handed = st.handed;
            t.at = st.at;
            t.pack = std::move(st.pack);
            if (st.ephemeral_of != 0) t.ephemeral_of = st.ephemeral_of;
            t.inq = std::move(st.inq);
            t.place = std::move(st.place);
            // a tab at a place has no pid here, and keepers up to 0.6.0 saved that as reaped:
            // `end` was then ignored for it for good (hang_up)
            if (!t.place.empty() && t.alive) t.reaped = false;
            t.argv = std::move(st.argv);
            t.env = std::move(st.env);
            t.took = st.took;
            t.restored = st.restored != 0;   // (written to disk again soon: disk_meta)
            tabs.push_back(std::move(t));
        }
        for (SavedLink& sl : s.links) {
            Link l;
            l.id = sl.id;
            l.conn = ipc::Conn::resume(sl.fd, std::move(sl.unsent));
            l.in.feed(sl.pending);
            l.greeted = sl.greeted != 0;
            l.quiet = sl.quiet != 0;
            l.places = sl.places != 0;
            l.prompts = sl.prompts != 0;
            l.yields = sl.yields != 0;
            l.held = sl.held != 0;
            l.lent = sl.lent != 0;
            l.local = sl.local != 0;
            l.parts = sl.parts != 0;
            l.behind = sl.behind != 0;
            l.early = sl.first != 0;
            // (an image before 0.6.3 did not say: a link that reads x-hand-lent is
            // hand's relay on another computer, and that has always answered ping)
            l.paced = sl.paced != 0 || (l.lent && !l.local);
            l.from = std::move(sl.from);
            l.who = std::move(sl.who);
            l.window = sl.window;
            for (const SavedShown& ss : sl.shown)
                l.shown.push_back(Shown{.tab = TabId{ss.tab}, .sent = ss.sent, .acked = ss.acked, .handed = ss.handed != 0,
                                        .packs = ss.packs != 0, .resync = ss.resync != 0, .thin = ss.thin != 0});
            if (!l.conn.ok()) l.close("its socket did not carry over");
            // ssh's askpass waits on a question this image does not carry: it
            // hears "no" and ssh asks again on its next try
            if (l.who == "hand askpass") l.close(nullptr);
            links.push_back(std::move(l));
        }
        for (SavedLayout& sl : s.layouts) layouts[std::move(sl.who)] = std::move(sl.data);
        for (const std::int32_t g : s.graves) graves.push_back(static_cast<pid_t>(g));
        start();
        std::string why;
        if (!relay->restore(s.relay, &why)) note("places did not carry over: %s", why.c_str());
        // what this keeper can do is this binary's, not the one the links
        // greeted: each hears it again (a relay on another computer learns
        // it can ask for tabs now; a window's watch, that it will be asked)
        for (Link& l : links)
            if (l.greeted && !l.quiet && !l.closed) l.send(hello());
    }

    ~Impl() override {
        for (Secret& s : secrets) wipe(s.text);
        try {
            disk_tick(true);   // THP §6.1: what is here now comes back next time
        } catch (const std::exception& e) {
            note("the tabs could not be kept on disk: %s", e.what());
        }
        relay.reset();   // its commands go first (it calls back into this)
        if (log != nullptr) std::fclose(log);
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void start() {
#if !MAYAG_OS_WINDOWS
        if (opt.exe.empty()) opt.exe = self_exe();
        exe_stamp = stamp(opt.exe);
        if (!opt.log.empty()) {
            const int fd = ::open(opt.log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
            if (fd >= 0) {
                struct stat st{};
                if (::fstat(fd, &st) == 0 && st.st_size > (1 << 20)) (void)::ftruncate(fd, 0);   // bounded: the last MiB or so
                log = ::fdopen(fd, "a");
                if (log == nullptr) ::close(fd);
            }
        }
#endif
        // askpass is this very binary: the image serving now, not a newer one on disk
        relay = std::make_unique<Relay>(*this, opt.address, self_exe());
        relay->second(opt.second);
    }

    /// One line in the log: when, which image, what.
    void note(const char* fmt, ...) {
        if (log == nullptr) return;
        char when[32];
        const std::time_t now = std::time(nullptr);
        std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", std::localtime(&now));
        std::fprintf(log, "%s keep[%u] gen %llu: ", when, static_cast<unsigned>(self_pid()), static_cast<unsigned long long>(generation));
        va_list ap;
        va_start(ap, fmt);
        std::vfprintf(log, fmt, ap);
        va_end(ap);
        std::fputc('\n', log);
        std::fflush(log);
    }

    Tab* tab(TabId id) {
        for (Tab& t : tabs)
            if (t.id == id) return &t;
        return nullptr;
    }

    // ── a command that ends unseen ──

    /// A window shows it (handed, or streamed to a link).
    [[nodiscard]] bool shown_anywhere(TabId id) const { return shown_by(id) != nullptr; }
    /// ...and the link it is shown on.
    [[nodiscard]] const Link* shown_by(TabId id) const {
        for (const Link& l : links)
            if (std::ranges::any_of(l.shown, [&](const Shown& s) { return s.tab == id; })) return &l;
        return nullptr;
    }

    /// A command that ran this long under the watch is worth a word (one
    /// running when the window let go always is: it was left to finish).
    static constexpr std::int64_t kTellAfterMs = 10000;

    void tell_finished(const Tab& t, const CommandWatch::Finished& f) {
        const std::string what = cut_text(!f.title.empty() ? f.title : !t.title.empty() ? t.title : std::string{"a command"}, 60);
        const std::string where = t.place.empty() ? std::string{} : " on " + t.place;
        std::string title = (f.code == 0 ? "\u2713 done" : "\u2717 failed (" + std::to_string(f.code) + ")") + where + " \u00B7 " + what;
        std::string body = "in a tab no window shows";
        if (f.ms >= 0) {
            const std::int64_t s = f.ms / 1000;
            body = "after " + (s >= 60 ? std::to_string(s / 60) + "m " + std::to_string(s % 60) + "s" : std::to_string(s) + "s") + ", " + body;
        }
        body += " \u00B7 open hand to see it";
        note("tab %llu: %s (%s)", static_cast<unsigned long long>(t.id), title.c_str(), body.c_str());
        if (opt.tell) opt.tell(title, body);
        else if (opt.notify) (void)proc::notify(proc::DesktopNote{.title = title, .body = body, .tag = "hand-keep-" + std::to_string(static_cast<std::uint64_t>(t.id)),
                                                                  .urgency = f.code == 0 ? 1 : 2});
    }

    // ── what links are told ────────────────────────────────────────────────

    /// By its computer's name, whoever is linked to several of them knows which of them another calls that.
    [[nodiscard]] Hello hello() const { return {.who = opt.who, .place = !opt.place.empty() ? opt.place : proc::host_name().substr(0, 64), .caps = caps()}; }
    [[nodiscard]] std::vector<std::string> caps() const {
        std::vector<std::string> c{"checkpoint", "layout", "handoff=" + std::string{pty_kind()},
                                   "snap=" + std::string{kPack} + "," + std::string{kVt}, "max=" + std::to_string(kMaxFrame),
                                   "x-hand-pid=" + std::to_string(self_pid()), "x-hand-gen=" + std::to_string(generation),
                                   "x-hand-since=" + std::to_string(since),
                                   "instance=" + instance, "ping"};
        if (!opt.disk.empty()) c.emplace_back("restore");
#if !MAYAG_OS_WINDOWS
        c.emplace_back("x-hand-upgrade");
        c.emplace_back("relay");
        c.emplace_back(ext::kCap);
#endif
        c.emplace_back(ext::kYieldCap);
        c.emplace_back(ext::kTitleCap);
        c.emplace_back(ext::kPeekCap);
        c.emplace_back(ext::kSizedCap);
        if (!refused.empty()) c.push_back("x-hand-refused=" + refused);
        return c;
    }

    /// `own`: this computer's alone, for another machine's keeper -- it reaches
    /// the other places itself (passed on, two that reach each other never stop).
    [[nodiscard]] Tabs listing(bool own = false) const {
        Tabs out;
        for (const Tab& t : tabs) {
            if (t.ephemeral_of) continue;   // a window's spare shell: nobody's tab yet (claim lists it)
            if (own && !t.place.empty()) continue;
            bool shown = false;
            for (const Link& l : links) shown = shown || std::ranges::any_of(l.shown, [&](const Shown& s) { return s.tab == t.id; });
            if (!shown && !t.place.empty()) shown = relay->elsewhere(t.id);   // a window on another machine has it
            // handed off, its window reads its folder, not we: ask the OS
            out.list.push_back(TabInfo{.id = static_cast<std::uint64_t>(t.id), .title = t.title, .cwd = t.handed ? folder_of(t) : t.cwd,
                                       .program = t.program, .cols = t.cols, .rows = t.rows,
                                       .state = t.restored                 ? TabInfo::State::restored
                                                : t.finished() || !t.alive ? TabInfo::State::ended
                                                : shown                  ? TabInfo::State::shown
                                                                         : TabInfo::State::free,
                                       .at = t.end(), .place = t.place});
        }
        return out;
    }
    void announce() {
        const Tabs now = listing();
        const Tabs own = listing(true);
        for (Link& l : links)
            if (l.greeted && !l.quiet) l.send(l.lent ? own : now);
        if (std::vector<ext::OpenTab> out = lent(); out != lent_told) {
            lent_told = std::move(out);
            for (Link& l : links)
                if (l.greeted && (l.yields || l.lent)) l.send(ext::Lent{.list = lent_told});
        }
    }
    /// This machine's tabs that no window here has, only a link from
    /// elsewhere (another computer's keeper, streaming it), and whose.
    [[nodiscard]] std::vector<ext::OpenTab> lent() const {
        std::vector<ext::OpenTab> out;
        for (const Tab& t : tabs) {
            if (!t.place.empty() || t.handed || t.ephemeral_of || t.restored || !t.alive || t.finished()) continue;
            if (const Link* by = shown_by(t.id))
                out.push_back(ext::OpenTab{.tab = static_cast<std::uint64_t>(t.id), .title = t.title, .cwd = t.cwd, .program = t.program, .by = by->from});
        }
        return out;
    }
    void announce_places() {
        const ext::Places now{.list = relay->places()};
        for (Link& l : links)
            if (l.greeted && l.places) l.send(now);
    }

    // ── Relay::Host: the places' tabs, as this keeper's own ───────────────────────

    TabId relay_add(const std::string& place, const TabInfo& info, int fd) override {
        const auto drop = [&] {
            ipc::close_handle(fd);
            return TabId::none;
        };
        if (std::ranges::count_if(tabs, [](const Tab& t) { return !t.finished(); }) >= static_cast<std::ptrdiff_t>(kMaxTabs)) return drop();
        Ring ring = Ring::make(opt.ring);
        if (!ring.ok()) return drop();
        Tab t;
        t.id = TabId{next_tab++};
        // the socket is this tab's "pty": read, written and handed on like one
        t.pty = std::make_unique<Pty>(PtyAdopt{.handles = {static_cast<std::intptr_t>(fd)}, .pid = -1, .kept = -1});
        if (!t.pty->ok()) return TabId::none;   // Pty closed it
        t.ring = std::move(ring);
        t.cols = clamp_cols(info.cols);
        t.rows = clamp_rows(info.rows);
        t.title = info.title;
        t.cwd = info.cwd;
        t.program = info.program;
        t.place = place;
        const TabId id = t.id;
        tabs.push_back(std::move(t));
        announce();
        return id;
    }
    void relay_meta(TabId id, const TabInfo& info) override {
        Tab* t = tab(id);
        if (t == nullptr) return;
        // (a place that keeps no titles says none: the one a window here read stays)
        if (!info.title.empty()) t->title = info.title;
        t->cwd = info.cwd;
        t->program = info.program;
        for (Link& l : links)
            if (l.showing(t->id) && !l.quiet) l.send(Meta{.tab = t->id, .title = t->title, .cwd = t->cwd, .program = t->program});
        titled = true;   // listed with the next probe: a place that renames a tab a thousand times a second costs one listing
    }
    void relay_ended(TabId id, std::int32_t code) override {
        Tab* t = tab(id);
        if (t == nullptr) return;
        t->code = code;
        // the last output and then EOF wait in the socket: a keeper that
        // reads it sees the EOF after them; a window it is handed to reads
        // them itself, and hears `ended` when it asks
        if (t->handed) {
            t->alive = false;
            t->reaped = true;
        }
    }
    void relay_opened(std::uint64_t link, std::uint32_t req, TabId id, const std::string& error) override {
        for (Link& l : links)
            if (l.id == link) l.send(Opened{.tab = id, .req = req, .error = error});
    }
    void relay_changed() override {
        weigh_secrets();
        announce_places();
        announce();
    }
    void relay_mode(TabId id, std::uint8_t flags) override {
        if (Tab* t = tab(id)) tell_mode(*t, flags);
    }
    void relay_note(const std::string& line) override { note("%s", line.c_str()); }
    void relay_peeked(std::uint64_t link, const ext::Peeked& p) override {
        for (Link& l : links)
            if (l.id == link && !l.closed) l.send(p);
    }
    [[nodiscard]] bool relay_asking(const std::string& place) const override {
        return std::ranges::any_of(questions, [&](const Question& q) { return q.prompt.place == place; });
    }
    [[nodiscard]] const std::string& relay_instance() const override { return instance; }

    // ── a look at a tab (ext peek) ───────────────────────────────────────────────────

    /// The tab's screen as it is now, for a window that only looks: nothing is
    /// attached or resized, and the window that shows it is not asked. The
    /// screen alone, in a model of its own that follows the ring from one look
    /// to the next -- a look costs what printed since the last one.
    void peek(Tab& t, std::uint64_t have, ext::Peeked& out) {
        using S = ext::Peeked::State;
        const std::uint64_t now = std::max(t.end(), t.at);
        const bool sized = t.peek && t.peek->screen.size().cols == t.cols && t.peek->screen.size().rows == t.rows;
        out.at = now;
        out.cols = t.cols;
        out.rows = t.rows;
        t.peeked = Clock::now();
        // nothing printed since the screen the asker has, at the size it was given: said in a
        // few bytes, whether or not a preview of it is still kept here (a window that glances
        // at every tab asks about many more than are kept)
        if (have == now && (sized || (t.told_cols == t.cols && t.told_rows == t.rows))) {
            out.state = S::same;
            return;
        }
        if (t.at < t.held()) cover(t, t.held());   // the checkpoint must reach the ring
        if (!sized || t.at > t.peek_at || t.peek_at < t.held()) {
            // from the checkpoint: a window's (it reads a handed tab), or this keeper's own
            if (!t.peek)   // one more preview: the one looked at longest ago makes room
                while (std::ranges::count_if(tabs, [](const Tab& x) { return x.peek.has_value(); }) >= static_cast<std::ptrdiff_t>(kMaxPeeks)) {
                    Tab* old = nullptr;
                    for (Tab& x : tabs)
                        if (x.peek && (old == nullptr || x.peeked < old->peeked)) old = &x;
                    old->peek.reset();
                }
            toe::term::Config cfg;
            cfg.scrollback_lines = 0;
            t.peek.emplace(std::move(cfg), toe::Extent{t.cols, t.rows});
            if (const std::string pk = t.model ? toe::term::pack(*t.model, 0) : t.pack; !pk.empty()) (void)toe::term::unpack(*t.peek, pk);
            // (a window's pack from before it changed size: made the tab's, or every look would start over)
            if (const toe::Extent grid{t.cols, t.rows}; t.peek->screen.size() != grid) toe::term::resize(*t.peek, grid);
            t.peek_at = t.at;
        }
        while (t.peek_at < t.end()) {   // what printed since
            const std::string more = t.since(t.peek_at, 1u << 20);
            if (more.empty()) break;
            (void)toe::term::feed_output(*t.peek, more);
            t.peek_at += more.size();
        }
        std::string data = toe::term::pack(*t.peek);
        if (data.size() > kMaxPeek) {
            out.why = "its screen is too much to preview";
            return;
        }
        out.state = S::screen;
        out.data.data = std::move(data);
        t.told_cols = t.cols;
        t.told_rows = t.rows;
    }

    // ── ssh's questions ────────────────────────────────────────────────────────────

    /// Is `text` ssh asking for something that stays true -- a password, a key's
    /// passphrase -- and not a code that is good once?
    static bool lasting(std::string_view text) {
        const auto says = [&](std::string_view w) {
            return std::ranges::search(text, w, [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; }).begin() != text.end();
        };
        return (says("password") || says("passphrase")) && !says("one-time") && !says("otp") && !says("code");
    }
    static void wipe(std::string& s) {
        std::ranges::fill(s, '\0');
        s.clear();
    }
    std::vector<Secret>::iterator forget(std::vector<Secret>::iterator s) {
        wipe(s->text);
        return secrets.erase(s);
    }
    void forget_place(const std::string& place) {
        for (auto s = secrets.begin(); s != secrets.end();) s = s->place == place ? forget(s) : s + 1;
    }
    void forget_one(const std::string& place, const std::string& asks) {
        for (auto s = secrets.begin(); s != secrets.end();) s = s->place == place && s->asks == asks ? forget(s) : s + 1;
    }
    /// A place changed: what was given to its run let ssh in (it is up), or the
    /// run ended without that -- then what was never right, or what ssh refused
    /// in words, is forgotten.
    void weigh_secrets() {
        if (secrets.empty()) return;
        const std::vector<ext::PlaceInfo> now = relay->places();
        for (auto s = secrets.begin(); s != secrets.end();) {
            const auto p = std::ranges::find_if(now, [&](const ext::PlaceInfo& i) { return i.name == s->place; });
            if (p == now.end()) {   // left: nothing of it is kept
                s = forget(s);
                continue;
            }
            const Relay::Run run = relay->run(s->place);
            if (s->pending && run.id == s->run && run.up) {
                s->proven = true;
                s->pending = false;
            } else if (s->pending && (run.id != s->run || !run.live)) {
                const std::string_view said = p->detail;
                const bool denied = said.find("ermission denied") != std::string_view::npos || said.find("uthentication") != std::string_view::npos;
                if (!s->proven || denied) {
                    note("place %s: what was given for \"%s\" did not let ssh in: forgotten", s->place.c_str(), s->asks.c_str());
                    s = forget(s);
                    continue;
                }
                s->pending = false;
            }
            ++s;
        }
    }

    void tell_prompt(const ext::Prompt& p) {
        for (Link& l : links)
            if (l.greeted && l.prompts) l.send(p);
    }
    /// A question is answered, or its asker went: every window puts it away.
    void settle(std::vector<Question>::iterator q) {
        ext::Prompt done = q->prompt;
        done.done = 1;
        questions.erase(q);
        tell_prompt(done);
    }

    // ── a tab's output ─────────────────────────────────────────────────────

    /// THP §5.3: how its tty treats keys, to every link that shows it and
    /// reads frames (a window it was handed to asks its pty itself).
    void tell_mode(Tab& t, int m) {
        if (m == t.mode) return;
        t.mode = m;
        if (m < 0) return;
        for (Link& l : links)
            if (const Shown* s = l.showing(t.id); s != nullptr && !s->handed && !l.quiet)
                l.send(Mode{.tab = t.id, .flags = static_cast<std::uint8_t>(m)});
    }
    void check_mode(Tab& t) {
        if (t.alive && t.pty && t.place.empty()) tell_mode(t, pty_mode(t.pty->fd()));
    }

    // ── THP §6.1: across this keeper's restart (a reboot) ─────────────────────────

    /// Worth bringing back: running (or back from disk, not yet revived) --
    /// not ending, not ephemeral, not another machine's tab we only list.
    [[nodiscard]] bool keeps(const Tab& t) const {
        if (t.restored) return true;
        if (!t.alive || t.hung_up || t.ephemeral_of) return false;
        return t.place.empty() || relay->keeps(t.id);
    }
    /// (not its folder: a `cd` prints, and what prints is written in its own time)
    [[nodiscard]] static std::string sig(const Tab& t) {
        return std::to_string(t.cols) + 'x' + std::to_string(t.rows) + '\0' + t.title + '\0' + t.program;
    }
    /// Where its program is now (a shell that cd'd), else where it started.
    [[nodiscard]] std::string folder_of(const Tab& t) const {
        if (const pid_t p = t.pid(); p > 0)
            if (std::string c = proc_cwd(p); !c.empty()) return c;
        return t.cwd;
    }

    /// `behind`: its program is printing right now and megabytes of that are
    /// not in the keeper's screen yet -- it is written as that screen has it,
    /// with no tail (disk_tick). `here`: by this thread, now (the keeper is
    /// going); else in a child if this process may have one (disk_fork), and
    /// what came of it is known at a later tick (disk_reap).
    void disk_write(Tab& t, bool behind, bool here) {
        // a long tail since the checkpoint: fold it in (as the ring would)
        if (t.at < t.held()) cover(t, t.held());
        // (...by the child, if one writes it: megabytes through the emulator, and
        // for a tab a window reads the unpacking of its whole screen first)
        const bool child = !here && forks();
        if (!child && !behind && t.end() - t.at > (1u << 20)) cover(t, t.end());
        const std::uint64_t upto = behind ? t.at : t.end();
        std::uint64_t upstream = 0;
#if !MAYAG_OS_WINDOWS
        if (!t.place.empty() && t.pty) {
            int unread = 0;   // dev's bytes in the socket the screen does not have yet
            if (::ioctl(t.pty->fd(), FIONREAD, &unread) != 0) unread = 0;
            upstream = relay->upstream_at(t.id, static_cast<std::size_t>(std::max(unread, 0)) + static_cast<std::size_t>(t.end() - upto));
        }
#endif
        // Packing the screen and its history, the checksum of megabytes, the
        // write and the fsync: a turn of 61 ms with a busy disk (the median; a tenth
        // of them over 130, the longest 658), on the one thread that carries every
        // tab to every link -- a tab on another machine shown through this keeper
        // stood still that long, for every tab that had printed, every thirty
        // seconds (1118 of the 1214 slow turns a keeper's log had in three hours
        // were these). A child is this process as it is now: it does all of that
        // with its own copy, and this one goes on.
        const auto stage = [&t, this, upto, upstream, child] {
            if (child && upto - t.at > (1u << 20)) cover(t, upto);   // (its own copy of the tab: the keeper's stays as it is)
            disk::Tab d;
            d.id = static_cast<std::uint64_t>(t.id);
            d.cols = t.cols;
            d.rows = t.rows;
            d.title = t.title;
            d.cwd = folder_of(t);
            d.program = t.program;
            d.place = t.place;
            d.pack = t.model ? toe::term::pack(*t.model) : t.pack;
            d.tail = t.since(t.at, static_cast<std::size_t>(upto - t.at));
            // (the ring went on under a child's feet, past what it was to write: not this time)
            if (d.tail.size() != upto - t.at) return disk::Staged{};
            d.upstream = upstream;
            d.saved = unix_now();
            d.argv = t.argv;
            d.env = t.env;
            return disk::stage(opt.disk, d);
        };
        t.disk_when = Clock::now();
#if !MAYAG_OS_WINDOWS
        if (!here && disk_fork(stage, DiskJob{.tab = t.id, .upto = upto, .said = sig(t)})) return;
#else
        (void)here;
#endif
        const disk::Staged s = stage();
        disk_wrote(t, s && disk::commit(s.tmp, s.dst), upto, sig(t));
    }
    /// A tab's file was written (or was not).
    void disk_wrote(Tab& t, bool ok, std::uint64_t upto, std::string said) {
        const bool failed = std::exchange(t.disk_failed, !ok);
        if (t.disk_failed) {   // still owed: tried again as a change is, said once
            if (!failed) note("tab %llu: could not be kept on disk", static_cast<unsigned long long>(t.id));
            return;
        }
        t.disk_end = upto;   // (behind: it has printed since, and is written again in its time)
        t.disk_sig = std::move(said);
    }

    /// This keeper writes to disk in a child (disk_fork): it is a process of
    /// its own, where there is fork, and no child of it is writing now.
    [[nodiscard]] bool forks() const noexcept {
#if MAYAG_OS_WINDOWS
        return false;
#else
        return opt.alone && !disk_job;
#endif
    }

#if !MAYAG_OS_WINDOWS
    /// Run `stage` in a child: a copy of this process as it stands (its
    /// screens, its rings), with none of its descriptors -- no pty, link or
    /// place is held open by it, and it answers nothing. What it staged it
    /// does not wait for itself: while a copy of the keeper lives, every page
    /// the keeper writes to is copied first (and on a machine short of memory
    /// that is a wait too: turns of 88 and 128 ms beside a flood, where the
    /// child sat out an fsync). It becomes `hand keep --sync`, which shares
    /// nothing with the keeper, for that. False: no child (this keeper is part
    /// of another program, or none could be had).
    template <class Stage>
    bool disk_fork(const Stage& stage, DiskJob job) {
        if (!opt.alone || disk_job) return false;
        const auto pid = mayag::os::start_copy([&] {
            // (its file is finished whatever ends the session meanwhile)
            for (const int sig : {SIGTERM, SIGINT, SIGHUP, SIGUSR2}) (void)std::signal(sig, SIG_IGN);
            disk::Staged s;
            try {
                std::vector<int> fds;
                std::error_code ec;
                for (const auto& e : std::filesystem::directory_iterator{"/dev/fd", ec})
                    if (const int fd = std::atoi(e.path().filename().c_str()); fd > 2) fds.push_back(fd);
                for (const int fd : fds) (void)::close(fd);
                s = stage();
                if (s) {
                    // this image, whatever is at its path by now (where there is such a name for it)
                    const std::string exe = std::filesystem::exists("/proc/self/exe", ec) ? std::string{"/proc/self/exe"} : self_exe();
                    (void)mayag::os::exec_keeping({exe, "keep", "--sync", s.tmp, s.dst}, {});
                }
            } catch (...) {
                s = {};
            }
            // (no exec: here, then. No destructor of this copy runs: its ptys are the keeper's)
            return s && disk::commit(s.tmp, s.dst) ? kSynced : 1;
        });
        if (!pid) return false;
        job.pid = static_cast<pid_t>(*pid);
        job.began = Clock::now();
        disk_job = std::move(job);
        return true;
    }
#endif

    /// What came of the write under way in a child, if it is done (`wait`:
    /// when it is). True: none is under way (any more).
    bool disk_reap(bool wait) {
#if MAYAG_OS_WINDOWS
        (void)wait;
        return true;
#else
        if (!disk_job) return true;
        const auto id = static_cast<std::uint64_t>(disk_job->pid);
        auto st = wait ? mayag::os::wait_child(id) : mayag::os::reap_child(id);
        if (!st && st.error().code == std::errc::operation_would_block) {
            if (Clock::now() - disk_job->began < kDiskChild) return false;
            st = mayag::os::end_child(id);   // a disk that does not answer: this write is given up on
        }
        const DiskJob job = *std::exchange(disk_job, std::nullopt);
        const bool ok = st && st->how == mayag::os::exit_status::kind::exited && st->code == kSynced;
        if (job.tab) {
            if (Tab* t = tab(*job.tab)) disk_wrote(*t, ok, job.upto, job.said);
        } else if (ok) {
            disk_index = job.said;
            disk_index_when = Clock::now();
        } else {
            note("could not keep the tabs on disk (%s)", opt.disk.c_str());
        }
        return true;
#endif
    }

    /// What changed goes to disk: a tab that opened, moved, resized or was
    /// renamed soon, one that only printed now and then, the index as the
    /// set of tabs, layouts or places changes. `all`: everything now (the
    /// keeper is going).
    void disk_tick(bool all) {
        if (opt.disk.empty()) return;
        const auto now = Clock::now();
        if (!all && now < disk_at) return;
        disk_at = now + 500ms;
        // one write at a time, and each file's after the one before it
        if (!disk_reap(all)) return;
        disk::Index idx;
        idx.instance = instance;
        idx.next_tab = next_tab;
        // The index first, when it has something new to say and every tab it names
        // has a file: it is what says a tab is there at all, and a write is one
        // child at a time -- behind a tab that is only written again (it printed,
        // it was resized) a new tab was not in it for another half second.
        bool unborn = false;
        for (const Tab& t : tabs)
            if (keeps(t)) {
                idx.tabs.push_back(static_cast<std::uint64_t>(t.id));
                unborn = unborn || !t.disk_when;
            }
        for (const auto& [who, data] : layouts) idx.layouts.push_back(disk::Layout{who, data});
        idx.relay = relay->save_cold();
        const std::string said = disk::encode(idx);   // (without its stamp: written only when it says something new)
        const bool index_due = !unborn && said != disk_index && (all || !disk_index_when || now - *disk_index_when >= kDiskSoon);
        const auto write_index = [&] {
            idx.saved = unix_now();
#if !MAYAG_OS_WINDOWS
            // (the files of tabs that ended go before the index that no longer names
            // them is in its place: one that names a tab with no file skips it)
            const auto stage = [&idx, this] {
                const disk::Staged s = disk::stage(opt.disk, idx);
                if (s) disk::prune(opt.disk, idx.tabs);
                return s;
            };
            if (!all && disk_fork(stage, DiskJob{.said = said})) return;
#endif
            if (!disk::write(opt.disk, idx)) {
                note("could not keep the tabs on disk (%s)", opt.disk.c_str());
                return;
            }
            disk::prune(opt.disk, idx.tabs);
            disk_index = said;
            disk_index_when = now;
        };
        if (index_due && !all) {
            write_index();
#if !MAYAG_OS_WINDOWS
            if (disk_job) return;   // (in a child: the tabs' turn is the next)
#endif
        }
        // One tab a turn (half a second): writing a tab is covering its tail,
        // packing its screen and history and an fsync of megabytes, all on the
        // one thread that carries every tab's output to its links -- every tab
        // that had printed went at the same turn, thirty seconds after the
        // last, and a keeper another machine reads through stood still for all
        // of them at once.
        bool wrote = false;
        unborn = false;
        for (Tab& t : tabs) {
            if (!keeps(t)) continue;
            if (t.restored && t.disk_when) continue;   // as it came back: on disk already
            const bool moved = t.disk_sig != sig(t);
            const bool printed = t.end() != t.disk_end;
            if (!t.disk_when || ((moved || printed) && (all || now - *t.disk_when >= (moved ? kDiskSoon : kDiskOutput)))) {
                if (wrote && !all) {   // (it stays due: the next turn's)
                    unborn = unborn || !t.disk_when;
                    continue;
                }
                // A tail of megabytes is folded into the screen before the write,
                // through the emulator, on this thread: a ring's worth (8 MB) of a tab
                // in full flood was a turn of 57 to 64 ms in which nothing went to any
                // link (a Dev build; every other turn of that flood is 3). Of a program
                // printing right now the file is out of date
                // before it is closed: it is written as the screen has it. Of one that
                // has stopped, the tail is folded in a little a turn, then written.
                bool behind = false;
                if (!all && t.end() - std::max(t.read_to(), t.held()) > (1u << 20)) {
                    behind = now - t.printed < kQuiet;
                    if (!behind && !forks()) {   // (a child folds it in itself, all of it)
                        cover(t, std::min<std::uint64_t>(t.end(), std::max(t.read_to(), t.held()) + std::max<std::size_t>(t.ring.cap() / 32, kChunk)));
                        wrote = true;
                        if (t.end() - t.read_to() > (1u << 20)) {
                            busy = true;
                            disk_at = now;
                            unborn = unborn || !t.disk_when;
                            continue;
                        }
                    }
                }
                disk_write(t, behind, all);
                wrote = true;
            }
        }
        if (unborn) return;   // (the index names no tab that has no file yet)
#if !MAYAG_OS_WINDOWS
        if (disk_job) return;   // (...nor one whose file is being written this moment)
#endif
        // (every tab it names has a file now: tabs that had none were written this turn)
        if (said != disk_index && (all || !disk_index_when || now - *disk_index_when >= kDiskSoon)) write_index();
    }

    /// At start: the tabs the last run kept (THP §6.1). Our own come back
    /// `restored` (a window that attaches one starts its program again);
    /// tabs at places come back running -- their programs never stopped --
    /// and the relay reaches the places again to resume them.
    void bring_back() {
        if (opt.disk.empty()) return;
        const auto idx = disk::read_index(opt.disk);
        if (!idx) return;
        next_tab = std::max(next_tab, idx->next_tab);
        for (const disk::Layout& l : idx->layouts)
            if (layouts.size() < kMaxLayouts && l.data.size() <= kMaxLayout) layouts[l.who.substr(0, 256)] = l.data;
        const std::uint64_t today = unix_now();
        std::vector<disk::Tab> back;
        for (const std::uint64_t id : idx->tabs) {
            if (back.size() >= kMaxTabs) break;
            auto d = disk::read_tab(opt.disk, id);
            if (!d) continue;
            if (d->saved + 30ull * 24 * 3600 < today) continue;   // a month untouched: let it go
            back.push_back(std::move(*d));
        }
        // a place's tabs: a socket each, as the relay makes them; the relay
        // takes those whose place it knows
        std::map<std::uint64_t, Relay::Cold> cold;
        std::map<std::uint64_t, int> ours;
#if !MAYAG_OS_WINDOWS
        for (const disk::Tab& d : back) {
            if (d.place.empty()) continue;
            auto pair = mayag::os::local_stream::pair();
            if (!pair) continue;
            cold[d.id] = Relay::Cold{.fd = pair->first.release(), .upstream = d.upstream};
            ours[d.id] = pair->second.release();
        }
#endif
        const std::vector<std::uint64_t> took = relay->restore_cold(idx->relay, cold);
        for (auto& [id, c] : cold)
            if (std::ranges::find(took, id) == took.end()) {
                ipc::close_handle(c.fd);
                ipc::close_handle(ours[id]);
                ours.erase(id);
            }
        std::size_t local = 0, far = 0;
        for (disk::Tab& d : back) {
            if (!d.place.empty() && !ours.contains(d.id)) continue;
            Ring ring = Ring::make(opt.ring);
            if (!ring.ok()) continue;
            Tab t;
            t.id = TabId{d.id};
            t.ring = std::move(ring);
            t.cols = clamp_cols(d.cols);
            t.rows = clamp_rows(d.rows);
            t.title = std::move(d.title);
            t.cwd = std::move(d.cwd);
            t.program = std::move(d.program);
            t.place = std::move(d.place);
            t.argv = std::move(d.argv);
            t.env = std::move(d.env);
            // the screen as it was: the checkpoint, then what came after
            try {
                toe::term::Model m{toe::term::Config{}, toe::Extent{t.cols, t.rows}};
                if (!d.pack.empty()) (void)toe::term::unpack(m, d.pack);
                (void)toe::term::feed_output(m, d.tail);
                if (t.place.empty()) (void)toe::term::feed_output(m, restart_note(m.screen.on_alt_screen()));
                t.pack = toe::term::pack(m);
            } catch (const std::exception& e) {
                note("tab %llu: its screen did not come back (%s)", static_cast<unsigned long long>(d.id), e.what());
            }
            if (t.place.empty()) {
                t.restored = true;   // alive, with no program until a window attaches it
                ++local;
            } else {
                t.pty = std::make_unique<Pty>(PtyAdopt{.handles = {static_cast<std::intptr_t>(ours[d.id])}, .pid = -1, .kept = -1});
                if (!t.pty->ok()) continue;
                ++far;
            }
            t.disk_when = Clock::now();   // on disk as it is
            t.disk_sig = sig(t);
            tabs.push_back(std::move(t));
        }
        if (local + far > 0) note("back from disk: %zu tabs here (their programs start again when shown), %zu at places", local, far);
    }

    /// What a restored tab's screen ends with: the old program's modes let
    /// go (the alternate screen, mouse, paste, keyboard), then a line that says so,
    /// below where the old program left the cursor. `alt`: it was on the
    /// alternate screen. Only then is that left: `?1049l` puts the cursor where
    /// DECSC last left it -- home, for a shell that never saved one -- on the
    /// main screen too, and the line then went over the screen's second row
    /// and the new shell's prompt over its third, whatever was there. (78
    /// cells: with a rule after it too it was 81, a row and one cell of the
    /// next at the width most terminals open with.)
    [[nodiscard]] static std::string restart_note(bool alt) {
        char when[32] = "";
        const std::time_t now = std::time(nullptr);
        std::tm tm{};
#if MAYAG_OS_WINDOWS
        (void)localtime_s(&tm, &now);
#else
        (void)localtime_r(&now, &tm);
#endif
        (void)std::strftime(when, sizeof when, "%Y-%m-%d %H:%M", &tm);
        return std::string{alt ? "\x1b[?1049l" : ""} + "\x1b[!p\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1006l\x1b[?2004l\x1b[?1004l\x1b[<99u\x1b]8;;\x1b\\" +
               "\r\n\x1b[2m── restarted " + when + ": the program before this ended with the computer\x1b[0m\r\n";
    }

    /// A restored tab's program starts again, in its folder (THP §6.1): its
    /// own shell or login if that is what it ran, else the default shell.
    bool revive(Tab& t, std::uint16_t cols, std::uint16_t rows) {
        PtySpec spec;
        spec.cols = clamp_cols(cols > 0 ? cols : t.cols);
        spec.rows = clamp_rows(rows > 0 ? rows : t.rows);
        spec.cwd = t.cwd;
        spec.env = t.env;
        if (runs_again(t.argv)) {
            spec.shell = t.argv.front();
            spec.args.assign(t.argv.begin() + 1, t.argv.end());
        }
        auto pty = std::make_unique<Pty>(spec);
        if (!pty->ok() && !spec.cwd.empty()) {   // its folder is gone: home
            spec.cwd.clear();
            pty = std::make_unique<Pty>(spec);
        }
        if (!pty->ok()) return false;
        t.pty = std::move(pty);
        t.restored = false;
        t.alive = true;
        t.reaped = false;
        t.cols = static_cast<std::uint16_t>(spec.cols);
        t.rows = static_cast<std::uint16_t>(spec.rows);
        t.disk_sig.clear();   // written again soon, as a live tab
        note("tab %llu: started again in %s", static_cast<unsigned long long>(t.id), t.cwd.empty() ? "~" : t.cwd.c_str());
        return true;
    }
    /// A program that is safe to run again unasked: a shell, or a login to
    /// another machine. Not `make deploy` -- nor `sh -c "make deploy"`, which
    /// is what `hand -e` starts.
    [[nodiscard]] static bool runs_again(const std::vector<std::string>& argv) {
        if (argv.empty()) return false;
        const std::string_view exe = argv.front();
        const auto slash = exe.find_last_of("/\\");
        std::string_view base = slash == std::string_view::npos ? exe : exe.substr(slash + 1);
        if (base.ends_with(".exe")) base.remove_suffix(4);
        if (base.starts_with('-')) base.remove_prefix(1);
        static constexpr std::string_view kLogins[] = {"ssh", "mosh", "et"};
        if (std::ranges::find(kLogins, base) != std::end(kLogins)) return true;
        static constexpr std::string_view kShells[] = {"sh",   "bash", "zsh", "fish", "nu",  "elvish", "xonsh", "ksh",       "mksh", "dash",
                                                       "tcsh", "csh",  "ion", "oil",  "osh", "pwsh",   "cmd",   "powershell"};
        if (std::ranges::find(kShells, base) == std::end(kShells)) return false;
        // -c, -lc, -ic; cmd's /c. (PowerShell's integration is -Command with -NoExit: still a shell.)
        return std::ranges::none_of(argv.begin() + 1, argv.end(), [](const std::string& a) {
            if (a == "/c" || a == "/C") return true;
            return a.size() >= 2 && a.size() <= 4 && a[0] == '-' && a[1] != '-' && a.back() == 'c';
        });
    }

    /// The checkpoint as a model, where it was a window's pack.
    static void wake(Tab& t, toe::Extent size) {
        t.model.emplace(toe::term::Config{}, size);
        if (!t.pack.empty()) (void)toe::term::unpack(*t.model, t.pack);
        t.pack.clear();
    }
    static void wake(Tab& t) { wake(t, t.at < t.sized_at ? toe::Extent{t.was_cols, t.was_rows} : toe::Extent{t.cols, t.rows}); }

    /// Fold [t.at, upto) into the keeper's own model: the checkpoint moves
    /// to `upto`, or to where what is not whole there began (Tab::read_to).
    /// Only for output nobody else covered. Each byte is read at
    /// the size it was drawn for: what printed before the grid last changed
    /// at the size it had then (a window's pack is that size), and the screen
    /// is made the tab's only once that is read.
    void cover(Tab& t, std::uint64_t upto) {
        if (const std::uint64_t had = t.read_to(); upto > had) try {
            const toe::Extent now{t.cols, t.rows};
            if (!t.model) wake(t, t.at < t.sized_at ? toe::Extent{t.was_cols, t.was_rows} : now);
            // a window that read for long without a checkpoint may have lapped
            // `at`: the screen then continues from what is left (rarely exact,
            // and the program's next redraw makes it so)
            std::uint64_t from = std::max(had, t.ring.first());
            if (from != had) t.model->parser.forget_unfinished();
            const auto read = [&](std::uint64_t to) {
                if (from < to) (void)toe::term::feed_output(*t.model, t.since(from, static_cast<std::size_t>(to - from)));
                from = std::max(from, to);
            };
            if (had < t.sized_at) read(std::min(t.sized_at, upto));
            if (upto >= t.sized_at && t.model->screen.size() != now) toe::term::resize(*t.model, now);
            read(upto);
            t.at = upto - t.model->parser.unfinished();
        } catch (const std::exception& e) {
            // a model the keeper could not keep: start over from a blank
            // screen rather than lose the tab (its next redraw fixes it)
            note("tab %llu: its screen could not be kept (%s): starting a fresh one", static_cast<unsigned long long>(t.id), e.what());
            t.model.reset();
            t.pack.clear();
            t.at = upto;
        }
        if (t.model && t.at < t.held()) {   // (what is not whole began before all that is left)
            t.at = t.read_to();
            t.model->parser.forget_unfinished();
        }
    }

    /// The keeper's screen of a tab stays close behind what the tab prints, a
    /// little a turn. What needs that screen where the tab stands -- a new size,
    /// an attach, a look at it -- reads all it lacks in one turn, and that was as
    /// much as a ring (8 MB, 25 to 50 ms) in which no tab's output went anywhere.
    /// (Not of a tab a window reads: that window's checkpoints are its screen.)
    void keep_close() {
        const auto lacks = [](const Tab& t) { return t.handed ? 0 : t.end() - std::max(t.read_to(), t.held()); };
        const auto far = [&](const Tab& t) { return lacks(t) > std::max<std::uint64_t>(t.ring.cap() / 16, kChunk); };
        const auto most = std::ranges::max_element(tabs, {}, lacks);
        if (most == tabs.end() || !far(*most)) return;
        cover(*most, std::max(most->read_to(), most->held()) + std::max<std::size_t>(most->ring.cap() / 32, kChunk));
        busy = busy || std::ranges::any_of(tabs, far);
    }

    /// The screen a link starts from, in a format it reads: a pack if it
    /// lists x-toe-pack-1, else `vt` -- which any terminal reads (THP §6).
    /// `thin`: the screen with the newest `near` rows of the history above it --
    /// set false when there is no more than that. (A tab that is a window's pack
    /// still, unread here, goes as it is: to a pack reader that is whole.)
    Snapshot snapshot_of(Tab& t, bool packs, bool* thin = nullptr, std::size_t near = 0) {
        // the checkpoint must reach the ring -- and the grid's last change: what
        // is sent after it is then all drawn for the size the tab has
        if (const std::uint64_t need = std::max(t.held(), std::min(t.sized_at, t.end())); t.at < need) cover(t, need);
        Snapshot s{.tab = t.id, .at = t.at, .cols = t.cols, .rows = t.rows};
        if (packs) {
            if (thin != nullptr && *thin && (!t.model || t.model->screen.primary_history_rows() <= static_cast<std::int64_t>(near))) *thin = false;
            s.format = std::string{kPack};
            s.data.data = !t.model ? t.pack : thin != nullptr && *thin ? toe::term::pack(*t.model, near) : toe::term::pack(*t.model);
            return s;
        }
        s.format = std::string{kVt};
        const auto vt = [&](const toe::term::Model& m) {
            if (thin != nullptr && *thin && m.screen.history_rows() <= static_cast<std::int32_t>(near) && !m.screen.on_alt_screen()) *thin = false;
            return thin != nullptr && *thin ? toe::term::vt_snapshot(m, near) : toe::term::vt_snapshot(m);
        };
        if (t.model) {
            s.data.data = vt(*t.model);
        } else {
            toe::term::Model m{toe::term::Config{}, toe::Extent{t.cols, t.rows}};
            if (!t.pack.empty()) (void)toe::term::unpack(m, t.pack);
            // a window's pack is the size of that window: `vt` means what it says
            // only at its own size, so it is made at the tab's (rewrapped first)
            if (m.screen.size().cols != t.cols || m.screen.size().rows != t.rows) toe::term::resize(m, toe::Extent{t.cols, t.rows});
            s.cols = static_cast<std::uint16_t>(m.screen.size().cols);
            s.rows = static_cast<std::uint16_t>(m.screen.size().rows);
            s.data.data = vt(m);
        }
        return s;
    }

    /// Make room in a full ring. Output a link has not been sent yet stays
    /// (the pty waits instead: the throttle a terminal always was) -- unless
    /// that link is more than half a ring behind: it will skip ahead with a
    /// fresh snapshot (§7) rather than hold the program back. What leaves is
    /// first covered. False: nothing could leave.
    bool make_room(Tab& t) {
        std::uint64_t keep_from = t.end();
        for (Link& l : links)
            for (Shown& s : l.shown) {
                if (s.tab != t.id || s.handed || s.resync) continue;
                if (t.end() - s.sent > t.ring.cap() / 2) s.resync = true;
                else keep_from = std::min(keep_from, s.sent);
            }
        const std::uint64_t base = t.held();
        // (a little at a time: covering is reading it as a terminal does, on the one
        // thread every tab and link of this keeper is served by -- a quarter of the
        // ring, 2 MB, was that thread away for tens of milliseconds every time a
        // flooding tab filled its ring, and every other tab's output waited)
        const std::uint64_t step = std::max<std::size_t>(t.ring.cap() / 32, kChunk);
        std::uint64_t to = std::min(keep_from, base + step);
        if (to <= base) return false;
        cover(t, to);
        // a picture longer than that: the screen stays where it began until it is
        // whole -- or, longer than the ring, is given up
        while (t.at <= base && to < keep_from) cover(t, to = std::min(keep_from, to + step));
        if (t.at <= base && keep_from < t.end()) return false;
        t.base = t.at <= base ? to : std::min(to, t.at);
        return true;
    }

    /// Add output already taken from the pty, covering what it pushes out: a
    /// read can bring more than the ring has room for, and what an append past
    /// it overwrites is lost for good.
    void take_in(Tab& t, std::string_view bytes) {
        while (!bytes.empty()) {
            const std::uint64_t held = t.end() - t.held();
            if (held >= t.ring.cap()) {
                if (make_room(t)) continue;
                cover(t, t.end());   // (a full ring's links are all told to skip ahead: not reached)
                t.base = t.end();
                continue;
            }
            const std::size_t n = std::min(bytes.size(), static_cast<std::size_t>(t.ring.cap() - held));
            t.ring.append(bytes.substr(0, n));
            bytes.remove_prefix(n);
        }
    }

    [[nodiscard]] bool may_read(Tab& t) {
        if (!t.alive || !t.pty || t.handed) return false;
        return t.end() - t.held() < t.ring.cap() || make_room(t);
    }

    void read(Tab& t) {
        // the wait list was made before this turn's messages: an `end` served
        // earlier in the turn may have taken this pty since (or handed it on)
        if (!t.alive || !t.pty || t.handed) return;
        scratch.clear();
        bool alive = true;
        // nobody looks: what it prints is watched for a command ending
        const bool unseen = t.was_shown && !shown_anywhere(t.id);
        if (unseen && !t.watching) {   // from now on: is a command running as the window let go?
            const std::uint64_t from = t.end() > 4096 ? t.end() - 4096 : 0;
            t.watch.begin(t.since(std::max(from, t.ring.first()), 4096), Clock::now());
            t.watching = true;
        }
        if (!unseen) t.watching = false;
        const std::uint64_t before = t.end();
#if MAYAG_OS_WINDOWS
        alive = pty_read(t.pty->fd(), scratch, 0);   // (as much as 1 MiB)
        take_in(t, scratch);
#else
        // never more than the ring has room for: a read past it would
        // overwrite output nobody has covered yet (lost for good) -- what
        // stays in the kernel waits for the next turn, after make_room.
        // Nor more than kReadTurn: a program that prints as fast as this reads
        // never runs dry, and into an empty ring (a flood's start, 8 MB of room)
        // that is one turn with nothing sent to any link for as long as it lasts.
        const std::size_t held = static_cast<std::size_t>(t.end() - t.held());
        std::size_t room = std::min(t.ring.cap() > held ? t.ring.cap() - held : 0, kReadTurn);
        char buf[65536];
        while (room > 0) {
            const ssize_t n = ::read(t.pty->fd(), buf, std::min(room, sizeof buf));
            if (n > 0) {
                t.ring.append(std::string_view{buf, static_cast<std::size_t>(n)});
                room -= static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            alive = false;   // EOF / EIO: the tty closed
            break;
        }
#endif
        if (t.watching && t.end() > before) {
            t.watch.feed(t.since(before, static_cast<std::size_t>(t.end() - before)), Clock::now());
            if (const auto f = t.watch.take(kTellAfterMs)) tell_finished(t, *f);
        }
        // a program that prints a prompt has just set its tty how it wants it
        if (t.end() > before) t.printed = Clock::now();
        if (t.end() > before) check_mode(t);
        if (!alive) {   // the tty closed: the program is leaving (reaped in bury)
            t.alive = false;
            t.dying_since = Clock::now();
            bury(t, Clock::now());
        }
    }

    /// Input the program has not taken yet, written as far as the pty takes
    /// it now -- never a blocking write: a program that does not read its
    /// input must not stall the keeper (and with it every other tab).
    void feed_input(Tab& t) {
        if (t.inq.empty() || !t.alive || !t.pty) return;
#if MAYAG_OS_WINDOWS
        t.pty->write(t.inq);   // ConPTY's input pipe: Pty::write is bounded there
        t.inq.clear();
#else
        while (!t.inq.empty()) {
            const ssize_t n = ::write(t.pty->fd(), t.inq.data(), t.inq.size());
            if (n > 0) {
                t.inq.erase(0, static_cast<std::size_t>(n));
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
            t.inq.clear();   // the tty is gone: the read side will say so
            return;
        }
#endif
    }

    // ── a program's end ────────────────────────────────────────────────────

    /// `end`, or the link of an ephemeral tab went: hang up, as a terminal
    /// closing does. SIGHUP to the program and the job it is running; SIGKILL
    /// after kGrace (bury). Never a blocking wait.
    void hang_up(Tab& t) {
        if (t.hung_up || t.reaped) return;
        if (!t.place.empty()) relay->end(t.id);   // the program is at its place: it ends there
        t.alive = false;
        t.hung_up = true;
        t.handed.reset();
        t.inq.clear();
        t.dying_since = Clock::now();
#if MAYAG_OS_WINDOWS
        t.pty.reset();   // ConPTY: closing it ends the program
        t.reaped = true;
#else
        if (const pid_t pid = t.pid(); pid > 0) {
            const pid_t fg = pty_foreground(t.pty->fd());
            using mayag::os::child_signal;
            const auto id = static_cast<std::uint64_t>(pid);
            mayag::os::signal_child(id, child_signal::hang_up);
            if (fg > 0 && fg != pid) mayag::os::signal_child(static_cast<std::uint64_t>(fg), child_signal::hang_up, mayag::os::stop_scope::tree);
            mayag::os::signal_child(id, child_signal::go_on);   // a stopped shell must run to take its hangup
        } else {
            t.reaped = true;
        }
#endif
        bury(t, Clock::now());
    }

    /// A dying tab: reap it if it has gone; past kGrace, SIGKILL what was hung
    /// up, or report a program that left its tty but lives on (gave_up: its
    /// pid goes to the graves when the tab does).
    void bury(Tab& t, Clock::time_point now) {
        if (t.alive || t.reaped || t.gave_up || !t.dying_since) return;
        if (t.pid() <= 0) {
            t.reaped = true;
            return;
        }
        if (const int c = t.pty->reap(); c >= 0) {
            t.reaped = true;
            t.code = c;
            t.pty.reset();   // reaped: the destructor only closes the master
            return;
        }
        if (now - *t.dying_since < kGrace) return;
#if !MAYAG_OS_WINDOWS
        if (t.hung_up && !t.killed) {
            // still our unreaped child: its pid cannot have been reused
            mayag::os::signal_child(static_cast<std::uint64_t>(t.pid()), mayag::os::child_signal::kill);
            t.killed = true;
            t.dying_since = now;
            note("tab %llu: its program ignored the hangup: killed", static_cast<unsigned long long>(t.id));
            return;
        }
#endif
        t.gave_up = true;
    }

    /// Children of tabs already gone: reap whatever has exited since.
    void reap_graves() {
#if !MAYAG_OS_WINDOWS
        std::erase_if(graves, [](pid_t p) {
            const auto st = mayag::os::reap_child(static_cast<std::uint64_t>(p));
            return st || st.error().code == std::errc::no_child_process;
        });
#endif
    }

    // ── one link's messages ────────────────────────────────────────────────

    void on(Link& l, const Hello& h) {
        // (again on a link that greeted: its end was replaced in place -- a
        // keeper on another computer, upgraded -- and what it reads is what
        // it says now; it is told everything as a new link is)
        l.greeted = true;
        l.who = h.who.substr(0, 256);
        if (const auto w = h.cap("window")) l.window = std::max<std::uint64_t>(std::strtoull(std::string{*w}.c_str(), nullptr, 10), kChunk);
        l.places = h.cap(ext::kCap).has_value();
        l.prompts = h.cap(ext::kPromptCap).has_value();
        l.yields = h.cap(ext::kYieldCap).has_value();
        l.held = h.cap(ext::kHeldCap).has_value();
        l.lent = h.cap(ext::kLentCap).has_value();
        l.local = h.cap("handoff").has_value();
        l.parts = h.cap(ext::kPartsCap).has_value();
        l.behind = l.parts && h.cap(ext::kBehindCap).has_value();
        l.early = l.parts && h.cap(ext::kFirstCap).has_value();
        l.paced = !l.local && h.cap("ping").has_value();
        // (measured, a link has on its way what it carries in the trip and a moment,
        // whatever its window: the window it gives a host that measures is this one)
        if (const auto w = h.cap(ext::kPacedWindowCap); w && l.paced)
            l.window = std::max(l.window, std::min<std::uint64_t>(std::strtoull(std::string{*w}.c_str(), nullptr, 10), kMaxWindow));
        l.from = h.place.substr(0, 64);
        l.send(hello());
        if (l.paced) l.mark(true);   // its round trip, before anything is in the way
        // the windows' layouts first: a window reading up to the listing has them
        for (const auto& [who, blob] : layouts) l.send(Layout{.who = who, .data = {blob}});
        l.send(listing(l.lent));
        if (l.yields || l.lent) l.send(ext::Lent{.list = lent()});
        // a window whose ear came up after its tab was asked for (it took the
        // tab this instant): it hears the asks still waiting
        if (l.yields)
            for (const Waiting& w : waiting) l.send(ext::Yield{.tab = static_cast<std::uint64_t>(w.attach.tab), .by = from_of(w.link)});
        if (l.places) l.send(ext::Places{.list = relay->places()});
        if (l.prompts)
            for (const Question& q : questions) l.send(q.prompt);
    }

    void on(Link& l, const Open& o) {
        if (!o.place.empty()) {   // THP §11: a relay opens it at that place
            relay->open(l.id, o);
            return;
        }
        if (std::ranges::count_if(tabs, [](const Tab& t) { return !t.finished(); }) >= static_cast<std::ptrdiff_t>(kMaxTabs)) {
            l.send(Opened{.req = o.req, .error = "this keeper holds " + std::to_string(kMaxTabs) + " tabs already"});
            return;
        }
        // what it runs is kept with the tab (and on disk): a command line, not a payload
        const auto bytes = [](const auto& list, auto&& size) {
            std::size_t n = 0;
            for (const auto& x : list) n += size(x);
            return n;
        };
        if (o.cwd.size() > 4096 || o.argv.size() > 4096 || o.env.size() > 4096 ||
            bytes(o.argv, [](const std::string& a) { return a.size(); }) > kMaxCommand ||
            bytes(o.env, [](const auto& kv) { return kv.first.size() + kv.second.size(); }) > kMaxCommand) {
            l.send(Opened{.req = o.req, .error = "its command or environment is too long"});
            return;
        }
        PtySpec spec;
        spec.cols = clamp_cols(o.cols);
        spec.rows = clamp_rows(o.rows);
        spec.cwd = o.cwd;
        spec.env = o.env;
        if (!o.argv.empty()) {
            spec.shell = o.argv.front();
            spec.args.assign(o.argv.begin() + 1, o.argv.end());
        }
        auto pty = std::make_unique<Pty>(spec);
        Ring ring = pty->ok() ? Ring::make(opt.ring) : Ring{};
        if (!pty->ok() || !ring.ok()) {
            l.send(Opened{.req = o.req, .error = "could not start " + (spec.shell.empty() ? std::string{"a shell"} : spec.shell)});
            return;
        }
        Tab t;
        t.id = TabId{next_tab++};
        t.pty = std::move(pty);
        t.ring = std::move(ring);
        t.cols = static_cast<std::uint16_t>(spec.cols);
        t.rows = static_cast<std::uint16_t>(spec.rows);
        t.cwd = o.cwd;
        t.argv = o.argv;
        t.env = o.env;
        if (o.flags & Open::kEphemeral) t.ephemeral_of = l.id;
        const TabId id = t.id;
        tabs.push_back(std::move(t));
        l.send(Opened{.tab = id, .req = o.req});
        announce();
    }

    void on(Link& l, const Attach& a) {
        Tab* t = tab(a.tab);
        if (t == nullptr) {
            l.send(Error{.tab = a.tab, .code = code::no_tab, .text = "no such tab"});
            return;
        }
        // one window shows a tab at a time (§8: the newest takes the size).
        // A pty handed to a window is that window's until it lets go: two
        // readers would split the output between them. One the user asked for
        // (take) is asked back first; this attach waits for that.
        const bool asked = std::exchange(t->wanted, std::nullopt) == l.id;   // spent by this attach, whoever has the tab
        // (the window that had it went this very turn: reap_links has not been yet)
        if (t->handed && std::ranges::any_of(links, [&](const Link& w) { return w.id == *t->handed && w.closed; })) take_back(*t);
        if (t->handed && *t->handed != l.id) {
            // asked only of a window that lets go when asked: one that cannot
            // (an older hand's) is refused now, not after the wait
            const bool lets_go = std::ranges::any_of(links, [&](const Link& w) { return w.id == *t->handed && w.held && !w.closed; });
            if (asked && lets_go) {
                // (asked again while it waits: that one ask, with this attach -- not another round of yields)
                if (const auto w = std::ranges::find_if(waiting, [&](const Waiting& x) { return x.link == l.id && x.attach.tab == a.tab; }); w != waiting.end()) {
                    w->attach = a;
                    return;
                }
                for (Link& w : links)
                    if (w.yields) w.send(ext::Yield{.tab = static_cast<std::uint64_t>(a.tab), .by = by_of(l)});
                waiting.push_back(Waiting{.link = l.id, .attach = a, .by = Clock::now() + kYieldWait});
                return;
            }
            l.send(Error{.tab = a.tab, .code = code::busy, .text = asked && !lets_go ? "the window that has it runs an older hand and cannot let go of it \u00B7 restart that window"
                                                                            : "another window has it"});
            return;
        }
        // the window that showed it until now is told (a relay there -- another
        // machine -- stops sending its keys into a tab it no longer shows)
        for (Link& other : links) {
            const auto gone = std::erase_if(other.shown, [&](const Shown& s) { return s.tab == a.tab; });
            if (gone > 0 && other.id != l.id) other.send(Error{.tab = a.tab, .code = code::taken, .text = "taken by another window"});
        }
        t->handed.reset();
        // §6.1: back from disk -- its program starts again, below its old screen
        if (t->restored && !revive(*t, a.cols, a.rows)) {
            l.send(Error{.tab = a.tab, .code = code::no_revive, .text = "its program could not be started again"});
            return;
        }
        if (a.cols > 0 && a.rows > 0) resize(*t, a.cols, a.rows);
        // dev's tab: our link to dev shows it too -- at this window's size (asked
        // for after it is known: dev's snapshot is made at the size it is asked at)
        if (!t->place.empty()) relay->want(t->id);
        const bool packs = std::ranges::find(a.formats, std::string{kPack}) != a.formats.end();
        // §5.2: how much input it took, before anything else of the tab's
        l.send(Took{.tab = a.tab, .upto = t->took});
        // §6: resume where the window is, if the ring still holds it -- and all
        // of it was drawn for this size: what was drawn for another window's is
        // a scrambled screen in this one, so that comes as a snapshot
        std::uint64_t from = 0;
        std::optional<Snapshot> snap;
        // (to a phone, its screen first: neither what it missed, if that is much, nor
        // all of what a tab printed since it was opened -- megabytes to read for the
        // last fifty lines)
        const bool hand = (a.flags & Attach::kHandoff) != 0;
        const bool ahead = (l.phone() || l.early) && !hand;
        bool thin = ahead;
        if (a.have != kNothing && a.have >= t->held() && a.have <= t->end() && a.have >= t->sized_at && !(ahead && l.phone() && t->end() - a.have > kFold / 4)) {
            from = a.have;
        } else if (t->at == 0 && t->pack.empty() && !t->model && t->held() == 0 && t->sized_at == 0 && !(ahead && t->end() > kChunk)) {
            from = 0;   // nothing to rebuild: all of it is here, drawn for this size
        } else {
            if (ahead) {
                if (t->end() - std::max(t->read_to(), t->held()) <= kFold) cover(*t, t->end());
                if (!t->model && t->pack.size() > kChunk) wake(*t);
            }
            snap = snapshot_of(*t, packs, &thin, kNearRows);
            from = snap->at;
        }
        if (snap && (hand || !l.parts)) l.send(*std::exchange(snap, std::nullopt));
        if (hand && handoff(l, *t, from)) {
            l.shown.push_back(Shown{.tab = a.tab, .sent = t->end(), .acked = t->end(), .handed = true, .packs = packs});
            l.quiet = true;
        } else {
            l.shown.push_back(Shown{.tab = a.tab, .sent = from, .acked = from, .packs = packs, .owed = from, .owed_since = Clock::now()});
            if (snap) start(l, l.shown.back(), std::move(*snap), thin);   // (in parts: pump sends them)
            if (t->mode >= 0) l.send(Mode{.tab = a.tab, .flags = static_cast<std::uint8_t>(t->mode)});   // §5.3
        }
        announce();
    }

    /// §2.3: give the window the pty and the ring. The keeper stops reading
    /// first (and keeps what its last read took), so every byte is the
    /// ring's before the window reads the next.
    bool handoff(Link& l, Tab& t, std::uint64_t from) {
        if (!t.pty || !t.alive) return false;
        std::vector<std::intptr_t> hs = pty_handles(t.pty->fd());
        if (hs.empty()) return false;
        scratch.clear();
        pty_pause(t.pty->fd(), scratch);
        take_in(t, scratch);
        hs.push_back(t.ring.handle());
        std::vector<std::uint64_t> names = l.conn.give(hs);
        if (names.size() != hs.size()) return false;
        t.handed = l.id;
        t.was_shown = true;
        t.watching = false;   // the window reads it now: watched again from wherever it lets go
        l.send(Handoff{.tab = t.id, .kind = pty_kind(), .from = from, .at = t.end(), .ring = t.ring.cap(),
                       .pid = static_cast<std::uint32_t>(t.pty->pid()), .handles = std::move(names)});
        return true;
    }

    /// The window a tab was handed to let go (detach, or its link ended):
    /// the keeper reads again, from wherever the window's tee left the ring.
    static void take_back(Tab& t) {
        t.handed.reset();
        t.base = t.held();
    }

    void resize(Tab& t, std::uint16_t cols, std::uint16_t rows, std::uint16_t px_w = 0, std::uint16_t px_h = 0) {
        cols = clamp_cols(cols);
        rows = clamp_rows(rows);
        // a zoom can keep the grid and change the cells' pixels: programs that
        // draw pictures (kitty, sixel) size them by pixels, so that is news too
        if (cols == t.cols && rows == t.rows && (px_w == 0 || px_w == t.px_w) && (px_h == 0 || px_h == t.px_h)) return;
        const bool grid = cols != t.cols || rows != t.rows;
        if (grid) {
            // what it printed until now was drawn for the old size: read as
            // that, before the screen becomes the new one. A window that has
            // it reads it itself and its checkpoints say the same -- until
            // then the old size is kept, for whoever reads it if none comes
            if (t.at < t.end() && (!t.handed || t.model)) cover(t, t.end());
            if (t.end() > t.sized_at) {   // (nothing printed since the last change: still the size before that)
                t.was_cols = t.cols;
                t.was_rows = t.rows;
            }
            t.sized_at = t.end();
            // a history on its way was made at the size before, and what is printed
            // from here on, which goes on top of it, is not: it is made anew
            for (Link& l : links)
                if (Shown* s = l.showing(t.id); s != nullptr && s->behind) {
                    s->going.reset();
                    s->behind = false;
                }
        }
        t.cols = cols;
        t.rows = rows;
        if (px_w > 0) t.px_w = px_w;
        if (px_h > 0) t.px_h = px_h;
        if (!t.place.empty()) relay->resize(t.id, cols, rows, t.px_w, t.px_h);
        else if (t.pty && t.alive) t.pty->resize(cols, rows, t.px_w, t.px_h);
        if (t.model && grid) toe::term::resize(*t.model, toe::Extent{cols, rows});
    }

    void on(Link& l, const In& i) {
        if (l.showing(i.tab) == nullptr) return;   // §5.1: only a shown tab takes input
        Tab* t = tab(i.tab);
        if (t == nullptr || !t->alive || !t->pty) return;
        if (t->inq.size() + i.data.data.size() > kInputCap) {
            note("tab %llu: its program is not reading: input dropped", static_cast<unsigned long long>(t->id));
            return;
        }
        t->inq += i.data.data;
        t->took += i.data.data.size();
        feed_input(*t);
    }
    void on(Link& l, const Size& s) {
        if (l.showing(s.tab) == nullptr) {
            // its attach waits for the window that has the tab: the size it gets it at is this one
            if (s.cols > 0 && s.rows > 0)
                for (Waiting& w : waiting)
                    if (w.link == l.id && w.attach.tab == s.tab) {
                        w.attach.cols = s.cols;
                        w.attach.rows = s.rows;
                    }
            return;
        }
        if (Tab* t = tab(s.tab); t && s.cols > 0 && s.rows > 0) resize(*t, s.cols, s.rows, s.px_w, s.px_h);
    }
    void on(Link& l, const Ack& a) {
        if (Shown* s = l.showing(a.tab)) {
            if (s->owed != kNothing && a.upto >= s->owed) s->owed = kNothing;   // it has read what its stream started with
            s->acked = std::clamp(a.upto, s->acked, s->sent);
        }
    }
    /// (taken, not copied: a screen with its history is megabytes, and a copy is
    /// that much new memory on the thread every link waits for -- 10 ms of a
    /// turn of 25 on a machine short of it, by this keeper's own log)
    void on(Link& l, Checkpoint& c) {
        Tab* t = tab(c.tab);
        if (t == nullptr || l.showing(c.tab) == nullptr || c.format != kPack) return;
        // a newer screen than the one kept, at an offset the ring can continue from
        if (c.at < t->at || c.at < t->held() || c.at > t->end()) return;
        t->pack = std::move(c.data.data);
        t->at = c.at;
        t->model.reset();   // the window's covers it now: the keeper's own model goes
    }
    void on(Link& l, const Detach& d) {
        if (Tab* t = tab(d.tab); t && t->handed == l.id) take_back(*t);
        std::erase_if(l.shown, [&](const Shown& s) { return s.tab == d.tab; });
        announce();
    }
    void on(Link&, const End& e) {
        if (Tab* t = tab(e.tab)) hang_up(*t);
    }
    void on(Link&, const Layout& lay) {
        if (lay.data.data.size() > kMaxLayout) return;
        if (!layouts.contains(lay.who) && layouts.size() >= kMaxLayouts) return;
        layouts[lay.who.substr(0, 256)] = lay.data.data;
    }
    void on(Link& l, const Claim& c) {
        if (Tab* t = tab(c.tab); t && t->ephemeral_of == l.id) {
            t->ephemeral_of.reset();
            announce();
        }
    }
    void on(Link& l, const Bye&) { l.close(nullptr); }
    void on(Link&, const Error&) {}
    // §7.1: answered at once; this keeper never pings its own windows (a
    // local socket does not stall), only its places (keep_relay.cpp) and
    // other computers' links (pump)
    void on(Link& l, const Ping& p) {
        // a window whose pty just closed asks how its program ended
        for (const Shown& s : l.shown)
            if (Tab* t = tab(s.tab); t != nullptr && t->handed == l.id) (void)handed_ended(*t);
        l.send(Pong{.id = p.id});
    }
    void on(Link& l, const Pong& p) { l.answered(p.id); }

    // x-hand-place (keep_wire.hpp)
    void on(Link& l, const ext::Reach& r) {
        std::string why;
        std::vector<std::string> argv = r.argv;
        if (argv.size() > 256) argv.clear();
        if (!relay->reach(r.name, std::move(argv), &why)) {
            l.send(Error{.code = code::place, .text = r.name + ": " + why});
            announce_places();
        }
    }
    void on(Link&, const ext::Leave& v) {
        forget_place(v.name);
        relay->leave(v.name);
    }
    /// The user asked for this tab on `l`: its attach, next, may ask the window
    /// that has it. A relayed tab another machine took follows here again
    /// (and that machine's window is told, Error 5, as this one was).
    void on(Link& l, const ext::Take& k) {
        Tab* t = tab(TabId{k.tab});
        if (t == nullptr) return;
        t->wanted = l.id;
        if (!t->place.empty()) relay->want(t->id);
    }
    /// The window that reads this tab says what its program called it. Only
    /// that window knows (a tab handed off is read by nobody else); listed for
    /// the others at the next probe, so a title that spins costs one listing a second.
    void on(Link& l, const ext::Named& n) {
        Tab* t = tab(TabId{n.tab});
        if (t == nullptr || l.showing(t->id) == nullptr) return;
        std::string title = n.title.substr(0, 256);
        std::erase_if(title, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; });
        if (title == t->title) return;
        t->title = std::move(title);
        if (!t->place.empty()) relay->name(t->id, t->title);   // its own keeper lists it too
        titled = true;
    }
    void on(Link& l, const ext::Peek& k) {
        ext::Peeked out{.req = k.req, .tab = k.tab};
        Tab* t = tab(TabId{k.tab});
        if (t == nullptr || t->ephemeral_of) {
            out.why = "no such tab";
            l.send(out);
            return;
        }
        if (!t->place.empty()) {   // its place holds its screen: asked, and its answer passed on (relay_peeked)
            relay->peek(l.id, k.req, t->id, k.have, k.wait != 0);
            return;
        }
        // (asked again before its answer: the look it had held is this one now)
        std::erase_if(peek_waits, [&](const PeekWait& w) { return w.link == l.id && w.tab == t->id; });
        // still as the asker has it, and it would wait: held until it changes (settle_peeks)
        if (k.wait != 0 && k.have == std::max(t->end(), t->at) && peek_waits.size() < kMaxPeekWaits) {
            t->peeked = Clock::now();
            peek_waits.push_back(PeekWait{.link = l.id, .req = k.req, .tab = t->id, .have = k.have, .cols = t->cols, .rows = t->rows, .by = Clock::now() + kPeekHold});
            return;
        }
        answer_peek(l, *t, k.req, k.have);
    }
    void answer_peek(Link& l, Tab& t, std::uint32_t req, std::uint64_t have) {
        ext::Peeked out{.req = req, .tab = static_cast<std::uint64_t>(t.id)};
        try {
            peek(t, have, out);
        } catch (const std::exception& e) {
            t.peek.reset();
            out = ext::Peeked{.req = req, .tab = static_cast<std::uint64_t>(t.id), .why = e.what()};
        }
        l.send(out);
    }
    /// The looks held for a change: answered once their tab printed (or was
    /// resized, or ended), `same` when it stayed as it was for kPeekHold.
    void settle_peeks() {
        if (peek_waits.empty()) return;
        const auto now = Clock::now();
        std::erase_if(peek_waits, [&](const PeekWait& w) {
            Link* l = nullptr;
            for (Link& x : links)
                if (x.id == w.link && !x.closed) l = &x;
            if (l == nullptr) return true;   // its asker went
            Tab* t = tab(w.tab);
            if (t == nullptr || t->finished()) {
                l->send(ext::Peeked{.req = w.req, .tab = static_cast<std::uint64_t>(w.tab), .why = "it ended"});
                return true;
            }
            const bool changed = std::max(t->end(), t->at) != w.have || t->cols != w.cols || t->rows != w.rows;
            if (!changed && now < w.by) {
                t->peeked = now;   // (looked at: its preview stays)
                return false;
            }
            answer_peek(*l, *t, w.req, changed ? (t->cols != w.cols || t->rows != w.rows ? kNothing : w.have) : w.have);
            return true;
        });
    }
    void on(Link& l, const ext::Ask& a) {
        const std::string place = a.place.substr(0, 64), text = a.text.substr(0, 1024);
        // a place's second link: only what was given for its first, and let ssh in
        if (a.quiet != 0) {
            const auto s = std::ranges::find_if(secrets, [&](const Secret& x) { return x.place == place && x.asks == text && x.proven && !x.pending; });
            if (a.kind == ext::Asking::secret && s != secrets.end()) l.send(ext::Answer{.id = a.id, .text = s->text});
            else l.send(ext::Answer{.id = a.id, .cancel = 1});
            return;
        }
        // given before, and it let ssh in: given again to a new run of the link.
        // Asked twice in one run: it was not right (a password changed there)
        if (a.kind == ext::Asking::secret)
            if (const auto s = std::ranges::find_if(secrets, [&](const Secret& x) { return x.place == place && x.asks == text; }); s != secrets.end()) {
                const Relay::Run run = relay->run(place);
                if (run.id != s->run && run.live) {
                    s->run = run.id;
                    s->pending = true;
                    l.send(ext::Answer{.id = a.id, .text = s->text});
                    note("place %s asks: %s (given before: answered from memory)", place.c_str(), text.c_str());
                    return;
                }
                note("place %s: what was given for \"%s\" did not let ssh in: forgotten", place.c_str(), text.c_str());
                (void)forget(s);
            }
        if (questions.size() >= kMaxQuestions) {
            l.send(ext::Answer{.id = a.id, .cancel = 1});
            return;
        }
        Question q{.id = next_question++, .asker = l.id, .ask = a.id,
                   .prompt = ext::Prompt{.place = place, .text = text, .kind = a.kind}};
        q.prompt.id = q.id;
        note("place %s asks: %s", q.prompt.place.c_str(), q.prompt.text.c_str());
        questions.push_back(q);
        // a notice (touch your key) has no answer: it is shown until ssh
        // ends the askpass that shows it -- the link closing settles it
        tell_prompt(q.prompt);
    }
    void on(Link&, const ext::Answer& a) {
        const auto q = std::ranges::find_if(questions, [&](const Question& x) { return x.id == a.id; });
        if (q == questions.end()) return;   // answered already (by another window), or its asker gave up
        for (Link& asker : links)
            if (asker.id == q->asker) asker.send(ext::Answer{.id = q->ask, .cancel = a.cancel, .text = a.text});
        // kept for the next time this place's link is made, if it lets ssh in now
        if (const Relay::Run run = relay->run(q->prompt.place);
            opt.remember && a.cancel == 0 && !a.text.empty() && a.text.size() <= 1024 && q->prompt.kind == ext::Asking::secret && lasting(q->prompt.text) && run.live) {
            forget_one(q->prompt.place, q->prompt.text);
            if (secrets.size() >= kMaxSecrets) (void)forget(secrets.begin());
            secrets.push_back(Secret{.place = q->prompt.place, .asks = q->prompt.text, .text = a.text, .run = run.id, .pending = true});
        }
        settle(q);
    }
    // channels (§13) come with the remote phase: refused, not ignored
    void on(Link& l, const Listen& m) { l.send(Listening{.lid = m.lid, .error = "channels: not yet"}); }
    void on(Link& l, const Connect& m) { l.send(Connected{.chan = m.chan, .error = "channels: not yet"}); }
    void on(Link&, const Connected&) {}
    void on(Link&, const Data&) {}
    void on(Link&, const Credit&) {}
    void on(Link&, const Shut&) {}

    void serve(Link& l) {
        scratch.clear();
        const int r = l.conn.read(scratch);
        if (r < 0) {
            l.close(nullptr);   // gone (a window closing, or crashing: the same to us)
            return;
        }
        l.in.feed(scratch);
        if (r > 0) l.heard = Clock::now();
        for (;;) {
            // (timed from its decoding: a checkpoint's megabytes are moved there)
            const auto began = Clock::now();
            auto m = l.in.next();
            if (!m) break;
            // §4.1: hello first, nothing before it
            if (!l.greeted && !std::holds_alternative<Hello>(*m)) {
                l.close("it spoke before saying hello");
                return;
            }
            if (l.closed) {
                // its socket broke under our answer: it said its piece and went
                // (a layout, a detach, a take, the answer to ssh's question, "try that
                // place again"...). What it said still counts; nothing that wants an
                // answer is served. (A password typed into a window went nowhere when
                // this keeper took over a second to say hello: the window's helper
                // had left by then, and ssh went on waiting.)
                const bool said = std::holds_alternative<Layout>(*m) || std::holds_alternative<Detach>(*m) || std::holds_alternative<End>(*m) ||
                                  std::holds_alternative<Checkpoint>(*m) || std::holds_alternative<Claim>(*m) ||
                                  std::holds_alternative<ext::Take>(*m) || std::holds_alternative<ext::Leave>(*m) ||
                                  std::holds_alternative<ext::Named>(*m) || std::holds_alternative<ext::Answer>(*m) ||
                                  std::holds_alternative<ext::Reach>(*m);
                if (!said || std::string_view{l.why == nullptr ? "" : l.why} != "its socket broke") return;
            }
            const unsigned type = std::visit([&](auto& msg) {
                on(l, msg);
                return static_cast<unsigned>(std::decay_t<decltype(msg)>::type);
            }, *m);
            if (const auto took = Clock::now() - began; took > slow_msg) {
                slow_msg = took;
                slow_type = type;
            }
        }
        if (l.in.bad()) l.close("it is not speaking THP");
    }

    // ── output to the links ────────────────────────────────────────────────

    /// A snapshot to a link: its stream starts over at it. Whole, or -- to a
    /// link that takes it so -- in parts that pump() sends as the link takes
    /// them, the other tabs' output between them: one frame of a screen with
    /// ten thousand lines above it is megabytes in front of every other tab's
    /// next byte.
    void start(Link& l, Shown& s, Snapshot&& snap, bool thin) {
        s.sent = s.acked = snap.at;
        s.resync = false;
        s.owed = snap.at;
        s.owed_since = Clock::now();
        s.thin = thin;
        s.behind = false;
        if (!l.parts) {
            l.send(snap);
            return;
        }
        s.going = std::move(snap);
        s.gone = 0;
        s.begun = false;
    }
    /// The next of a snapshot going in parts, as far as the link takes it now
    /// (`all`: whatever it takes). True: none is on its way (any more).
    bool send_parts(Link& l, Shown& s, bool all) {
        while (s.going && !l.closed && (all || (l.conn.queued() < kQueued && l.room()))) {
            std::string& d = s.going->data.data;
            const std::size_t most = all ? kChunk : l.chunk();
            // (a thin one is said to be by a part, if an empty one)
            if (const bool first = !std::exchange(s.begun, true); first || d.size() - s.gone > most) {
                if (!first || s.thin || s.behind || d.size() > most) {
                    const std::size_t n = d.size() - s.gone > most ? most : 0;
                    l.send(ext::Part{.tab = static_cast<std::uint64_t>(s.tab), .first = first, .thin = static_cast<std::uint8_t>(s.behind ? 2 : s.thin ? 1 : 0), .data = {d.substr(s.gone, n)}});
                    s.gone += n;
                    l.between();
                    continue;
                }
            }
            d.erase(0, s.gone);
            l.send(*s.going);
            s.going.reset();
            if (std::exchange(s.behind, false)) s.thin = false;   // (it has all of it now)
        }
        return !s.going;
    }
    /// When that is worth beginning: once the program has done with what its new
    /// size had it print (all of its own over again, some of them: the history is
    /// another then), but not later than a second for one that never rests.
    [[nodiscard]] static Clock::time_point history_due(const Shown& s, const Tab& t) {
        return std::max(s.owed_since + kHistoryAfter, std::min(t.printed + kQuiet, s.owed_since + 1s));
    }
    /// The history behind a screen this link was sent ahead of it, once it has all
    /// that was printed: made there, so that what comes next goes on top of it. Last
    /// in a turn: nothing any tab prints waits for it.
    void send_history(Link& l, Shown& s, Tab& t) {
        if (!s.going && s.thin && !s.resync && s.sent == t.end() && history_due(s, t) <= Clock::now() && l.conn.queued() < kQueued && l.room() && !l.closed) {
            if (t.read_to() < t.end()) {
                cover(t, std::min<std::uint64_t>(t.end(), std::max(t.read_to(), t.held()) + std::max<std::size_t>(t.ring.cap() / 32, kChunk)));
                busy = true;
            }
            if (t.at != s.sent) {   // in the middle of a sequence: with what ends it -- or, if nothing does, from where that began
                if (t.read_to() == t.end() && Clock::now() - t.printed >= kQuiet) start(l, s, snapshot_of(t, s.packs), false);
                return;
            }
            s.going = snapshot_of(t, s.packs);
            s.gone = 0;
            s.begun = false;
            s.behind = true;
        }
        if (s.behind) (void)send_parts(l, s, false);
    }

    void pump(Link& l) {
        // Who has least to say goes first, and a little is sent whatever waits in
        // the socket: a key's echo, a prompt, a spinner's frame go in ahead of a
        // flood's next chunk. In the order the tabs were shown, a flood shown
        // first filled the queue every turn and the tab after it found it full --
        // on a link slower than the flood, turn after turn: its echo waited for
        // the flood to pause.
        pump_order.clear();
        std::uint64_t waiting_out = 0;
        for (std::uint32_t i = 0; i < l.shown.size(); ++i) {
            const Shown& s = l.shown[i];
            const Tab* t = tab(s.tab);
            const std::uint64_t screen = s.going && !s.behind ? s.going->data.data.size() - s.gone + 1 : 0;
            pump_order.emplace_back(screen + (t == nullptr || s.handed || s.sent >= t->end() ? 0 : t->end() - s.sent), i);
            waiting_out += pump_order.back().first;
        }
        if (pump_order.size() > 1) std::ranges::sort(pump_order);   // (least first; as shown among equals)
        if (l.paced) {
            const auto now = Clock::now();
            if (!l.marks.empty() && now - l.marks.front().at >= kMarkLost) l.lost();
            // The computer there may be gone and nothing here say so (asleep, on
            // another network: ssh's end here stays up for minutes, or hours).
            // Its tabs were listed as shown by it all that while, so when it came
            // back by a new link it took its own tabs for another computer's.
            // (by a ping it did not answer, not by the silence: that may be this
            // keeper's own, stopped for a while)
            if (l.asked > l.heard) {
                if (now - l.asked >= kLinkDead) return l.close("it stopped answering");
            } else if (now - l.heard >= kLinkQuiet) {
                l.asked = now;
                if (l.marks.empty()) l.mark(l.put == l.got);   // (else one is on its way)
            }
            // (HAND_LINK_TRACE: what the link is taken to carry, as it changes -- twenty lines a second of a flood)
            if (static const bool trace = std::getenv("HAND_LINK_TRACE") != nullptr; trace && (l.put != l.got || waiting_out != 0) && now - l.traced_at >= 50ms) {
                l.traced_at = now;
                note("link %llu now: %.0f KB/s, round trip %.1f ms, %llu of %llu KB on its way, %zu marks, %zu KB not yet in its socket, %llu KB waiting%s%s%s",
                     static_cast<unsigned long long>(l.id), l.rate() / 1e3, l.trip() * 1e3, static_cast<unsigned long long>((l.put - l.got) >> 10),
                     static_cast<unsigned long long>(l.most >> 10), l.marks.size(), l.conn.queued() >> 10, static_cast<unsigned long long>(waiting_out >> 10),
                     l.rising ? ", rising" : "", l.known ? "" : ", not known yet", l.emptying ? ", emptying" : "");
            }
            if (l.known && (l.most > 2 * l.noted || 2 * l.most < l.noted) && now - l.noted_at >= 5s) {
                note("link %llu (%s): it carries %.0f KB/s, round trip %.1f ms: %llu KB on its way at most", static_cast<unsigned long long>(l.id), l.who.c_str(),
                     l.rate() / 1e3, l.trip() * 1e3, static_cast<unsigned long long>(l.most >> 10));
                l.noted = l.most;
                l.noted_at = now;
            }
            // The round trip is timed by a mark with nothing before it. On a link
            // that is never empty (a flood) there is no such mark, and one timed
            // behind what is on its way says a longer trip, which lets more be on
            // its way, which says a longer one still: so, now and then, the link is
            // let run empty first -- kAhead of it, every kTripAge. Not for long: a
            // link another tab's frames keep busy is timed another time.
            if (l.stale(now)) {
                if (l.put == l.got) {
                    if (waiting_out != 0) l.mark(true);
                } else if (l.trip_n != 0 && !std::exchange(l.emptying, true)) {
                    l.emptying_since = now;
                } else if (l.emptying && now - l.emptying_since >= 500ms) {
                    l.emptying = false;
                    l.trip_at = now;
                }
            }
        }
        for (const auto& [waits, at] : pump_order) {
            Shown& s = l.shown[at];
            Tab* t = tab(s.tab);
            if (t == nullptr || s.handed) continue;
            if (!s.behind && !send_parts(l, s, false)) continue;   // its screen first: what printed since follows it
            // behind what the keeper still holds (or marked so): skip ahead (§7),
            // once it has acked what its stream last started with. To a link that
            // takes it so, with the screen alone: a flood that outruns the link is
            // one skip after another, and the history each time is megabytes that
            // the next skip throws away -- the whole comes once, when it has caught up.
            const bool lapped = s.sent < t->held();
            // (a phone sooner, when it is more behind than a moment of its link: a
            // program that prints all it ever said again at a new size -- the phone's,
            // as it opens the tab -- was seconds of that running by)
            const bool late = l.phone() && t->end() - s.sent > std::max<std::uint64_t>(kFold / 4, static_cast<std::uint64_t>(l.rate() * kMoment));
            const bool behind = s.resync || lapped || late;
            // Its program has stopped for now, or it has caught up: where the tab
            // stands, whole. At the END of what was printed -- the checkpoint is as
            // much as a ring behind that (8 MB: most of a second of a LAN, eight of a
            // slow link, all of it scrolling by after the program had stopped), so
            // the ring is read up to its end first, a little a turn.
            const bool quiet = Clock::now() - t->printed >= kQuiet;
            const bool caught = !behind && s.sent == t->end(), due = s.thin && history_due(s, *t) <= Clock::now();
            const bool whole = l.behind ? false : l.phone() ? due && caught : (due && (quiet || caught)) || (behind && quiet);
            // (lapped under a screen never acked: nothing can follow that screen, so a
            // terminal that acks only output -- THP before it said a snapshot is acked,
            // hand before 0.6.3 -- has nothing to ack and the tab stood still for good.
            // It is skipped ahead again once it has taken all it was sent and has been
            // heard from since: it reads. One that does not is sent nothing more.)
            const bool free = s.owed == kNothing || (lapped && l.conn.queued() == 0 && l.heard > s.owed_since + kOwedWait);
            if ((behind || whole) && free && l.conn.queued() < kQueued && l.room() && !l.closed) {
                if (whole && t->read_to() < t->end()) {
                    cover(*t, std::min<std::uint64_t>(t->end(), std::max(t->read_to(), t->held()) + std::max<std::size_t>(t->ring.cap() / 32, kChunk)));
                    busy = true;
                    if (t->read_to() < t->end()) continue;
                }
                bool thin = !whole && l.parts;
                if (l.phone() && !whole) {   // (where it stands, its history to follow)
                    if (t->end() - std::max(t->read_to(), t->held()) <= kFold) cover(*t, t->end());
                    if (!t->model && t->pack.size() > kChunk) wake(*t);
                }
                Snapshot snap = snapshot_of(*t, s.packs, &thin, l.phone() ? kNearRows : 0);
                start(l, s, std::move(snap), thin);
                if (!send_parts(l, s, false)) continue;
            }
            const bool little = waits != 0 && waits <= kLittle;
            while (s.sent < t->end() && s.sent >= t->held() && s.sent - s.acked < l.window &&
                   ((l.conn.queued() < kQueued && l.room()) || (little && l.room_for_little() && l.conn.queued() < kQueued + kLittleRoom)) && !l.closed) {
                const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>({t->end() - s.sent, l.chunk(), l.window - (s.sent - s.acked)}));
                std::string bytes = t->since(s.sent, n);
                if (bytes.size() != n) break;   // lapped while copying: resync next turn
                l.send(Out{.tab = s.tab, .data = {std::move(bytes)}});
                s.sent += n;
                l.between();
            }
        }
        for (Shown& s : l.shown)
            if (Tab* t = l.behind && !s.handed ? tab(s.tab) : nullptr) send_history(l, s, *t);
        if (l.paced && !l.closed) {
            // (it stood all but empty and we had no more for it: what arrives over a
            // span with this in it is what we sent, the least the link carries.
            // Full of the round trip's worth it carries all it can, room or no room --
            // if what is on its way has been for longer than the trip takes, that is:
            // behind something. By the amount alone, one frame of 4 KB on an idle
            // link (a listing, a screen redrawn) was a full link carrying 1 KB/s, and
            // from then on every such frame was: 8 KB on its way at most, whatever the
            // link, and a flood had to find what it carries from there.)
            const bool queued_up = l.trip_n != 0 && !l.marks.empty() && Clock::now() - l.marks.front().at > std::chrono::duration<double>(l.trip()) + kAhead;
            if (l.room() && l.conn.queued() < kQueued &&
                !(queued_up && static_cast<double>(l.put - l.got) >= l.rate() * l.trip() + static_cast<double>(kFlightMin / 2)))
                l.slack_at = l.put;
            // a mark for every quantum of what may be on its way (between, as it
            // went); the first at once, and the last of it when the link is to run empty
            if (const std::uint64_t fresh = l.put - l.marked;
                fresh != 0 && (fresh >= l.quantum() || (l.marks.empty() && (fresh >= kMarkLeast || l.emptying)))) {
                l.mark(false);
            } else if (fresh != 0 && l.marks.empty()) {
                // (a key's echo, and nothing else out: as good as there -- else the
                // link never counts as empty, and is never timed alone)
                l.got = l.marked = l.put;
                l.empty_at = Clock::now();
            }
        }
        // a finished tab says so after its last byte
        std::erase_if(l.shown, [&](const Shown& s) {
            const Tab* t = tab(s.tab);
            if (t == nullptr) return true;
            if (!t->finished() || s.going || (!s.handed && (s.sent < t->end() || s.thin))) return false;
            l.send(Ended{.tab = s.tab, .code = t->code});
            return true;
        });
    }

    void reap_links() {
        bool changed = false;
        for (Link& l : links) {
            if (!l.closed) continue;
            changed = true;
            // (said for a link that had a tab, or that was closed for what it did: one that
            // said its piece and went before our answer -- a window saving its layout, a look,
            // `hand keep --status` -- is every other line of a day's log otherwise: 2398 of 4430)
            const bool had = !l.shown.empty() || std::ranges::any_of(tabs, [&](const Tab& t) { return t.handed == l.id || t.ephemeral_of == l.id; });
            if (l.why != nullptr && (had || std::string_view{l.why} != "its socket broke"))
                note("link %llu (%s) dropped: %s", static_cast<unsigned long long>(l.id), l.who.c_str(), l.why);
            // a window that went without a word (closed, crashed, updated):
            // what was handed to it comes back, the program lives on
            for (Tab& t : tabs)
                if (t.handed == l.id) take_back(t);
            // ephemeral tabs (spare shells) go with the link that opened them
            for (Tab& t : tabs)
                if (t.ephemeral_of == l.id && t.alive) hang_up(t);
            // askpass gave up (ssh ended it): its question is no longer asked
            for (auto q = questions.begin(); q != questions.end();)
                if (q->asker == l.id) {
                    settle(q);
                    q = questions.begin();
                } else {
                    ++q;
                }
        }
        std::erase_if(links, [](const Link& l) { return l.closed; });
        // an ended tab nobody shows has nothing left to say
        const auto before = tabs.size();
        std::erase_if(tabs, [&](Tab& t) {
            if (!t.finished()) return false;
            for (const Link& l : links)
                if (std::ranges::any_of(l.shown, [&](const Shown& s) { return s.tab == t.id; })) return false;
            if (const pid_t p = t.pid(); p > 0) graves.push_back(p);   // it may exit later: reaped then
            if (!t.place.empty()) relay->forget(t.id);
            return true;
        });
        if (changed || tabs.size() != before) announce();
    }

    /// The attaches waiting for a window to let go: served once it has,
    /// refused when it does not in time.
    /// Who asks, as the window asked hears it: that computer's own name;
    /// "": a window of this computer (the tab moves, it is not lent). A
    /// keeper elsewhere that does not name itself is still elsewhere.
    [[nodiscard]] static std::string by_of(const Link& l) {
        return !l.from.empty() ? l.from : l.local ? std::string{} : std::string{"another computer"};
    }
    [[nodiscard]] std::string from_of(LinkId id) const {
        for (const Link& l : links)
            if (l.id == id) return by_of(l);
        return {};
    }
    void settle_waiting() {
        const auto now = Clock::now();
        for (std::size_t i = 0; i < waiting.size();) {
            const Tab* t = tab(waiting[i].attach.tab);
            const bool free = t == nullptr || !t->handed || *t->handed == waiting[i].link;
            if (!free && now < waiting[i].by) {
                ++i;
                continue;
            }
            const Waiting w = std::move(waiting[i]);
            waiting.erase(waiting.begin() + static_cast<std::ptrdiff_t>(i));
            for (Link& l : links)
                if (l.id == w.link && !l.closed) {
                    if (free) on(l, w.attach);
                    else      // asked, and it kept the tab: said as that (nothing is taken from a window)
                        l.send(Error{.tab = w.attach.tab, .code = code::busy, .text = "the window that has it did not let go \u00B7 it may be busy, or asleep"});
                }
        }
    }

    /// A handed-off tab's program: nobody here reads its EOF, so ask.
    bool handed_ended(Tab& t) {
        if (!t.alive || !t.pty) return false;
        const int c = t.pty->reap();
        if (c < 0) return false;
        t.alive = false;
        t.reaped = true;
        t.code = c;
        t.dying_since = Clock::now();
        return true;
    }

    void probe() {
        for (Tab& t : tabs)   // a preview nobody looks at any more: its model goes
            if (t.peek && Clock::now() - t.peeked > kPeekIdle) t.peek.reset();
        for (Tab& t : tabs) {
            if (!t.alive || !t.pty || !t.place.empty()) continue;   // a place's tab: its place says (relay_meta)
            if (t.handed && handed_ended(t)) continue;
            check_mode(t);   // a mode set with nothing printed (a password read after its prompt)
            const pid_t pg = pty_foreground(t.pty->fd());
            std::string name = pg > 0 ? proc_name(pg) : std::string{};
            // where it is now (a shell that cd'd): what the tabs page, another computer's
            // window and a restart go by
            std::string where = folder_of(t);
            if (name == t.program && where == t.cwd) continue;
            t.program = std::move(name);
            t.cwd = std::move(where);
            titled = true;   // (the listing says it too: the tabs page, a keeper on another computer)
            for (Link& l : links)
                if (l.showing(t.id) && !l.quiet) l.send(Meta{.tab = t.id, .title = t.title, .cwd = t.cwd, .program = t.program});
        }
        reap_graves();
        watch_binary();
    }

    // ── becoming a new binary (POSIX) ──────────────────────────────────────

    /// Options::auto_upgrade: the binary this image runs was replaced on
    /// disk. Once the new one has sat still for kSettle (a linker or package
    /// manager done writing it), become it -- unless that very version
    /// already failed to take over.
    void watch_binary() {
#if !MAYAG_OS_WINDOWS
        if (!opt.auto_upgrade || !exe_stamp.ok) return;
        const Stamp now = stamp(opt.exe);
        if (!now.ok || now == exe_stamp || now == exe_failed) {
            exe_changed.reset();
            return;
        }
        // changed: wait until it stops changing
        if (!exe_changed || !(now == exe_seen)) {
            exe_changed = Clock::now();
            exe_seen = now;
            return;
        }
        if (Clock::now() - *exe_changed < kSettle || !waiting.empty()) return;
        exe_changed.reset();
        std::string why;
        if (!upgrade(&why)) exe_failed = now;
#endif
    }

    [[nodiscard]] Saved save() {
        Saved s;
        s.magic = kStateMagic;
        s.format = kStateFormat;
        s.address = opt.address;
        s.place = opt.place;
        s.who = opt.who;
        s.exe = opt.exe;
        s.log = opt.log;
        s.ring = opt.ring;
        s.linger_ms = opt.linger_ms;
        s.auto_upgrade = opt.auto_upgrade ? 1 : 0;
        s.one_link = opt.second ? 0 : 1;
        s.listen_fd = listener.native();
        s.lock_fd = listener.lock_native();
        s.listen_path = listener.path();
        s.next_tab = next_tab;
        s.next_link = next_link;
        s.generation = generation;
        s.since = since;
        s.instance = instance;
        s.disk = opt.disk.empty() ? std::string{"-"} : opt.disk;
        const auto now = Clock::now();
        for (const Tab& t : tabs) {
            SavedTab st;
            st.id = static_cast<std::uint64_t>(t.id);
            st.pty_fd = t.pty ? t.pty->fd() : -1;
            st.pid = static_cast<std::int32_t>(t.pid());
            st.alive = t.alive;
            st.reaped = t.reaped || (t.place.empty() && t.pid() <= 0);
            st.hung_up = t.hung_up;
            st.killed = t.killed;
            st.gave_up = t.gave_up;
            st.dying_ms = t.dying_since ? std::chrono::duration_cast<std::chrono::milliseconds>(now - *t.dying_since).count() : -1;
            st.code = t.code;
            st.cols = t.cols;
            st.rows = t.rows;
            st.program = t.program;
            st.title = t.title;
            st.cwd = t.cwd;
            st.ring_fd = t.ring.handle();
            st.base = t.base;
            st.handed = t.handed.value_or(0);
            st.at = t.at;
            st.ephemeral_of = t.ephemeral_of.value_or(0);
            st.pack = t.model ? toe::term::pack(*t.model) : t.pack;
            st.inq = t.inq;
            st.place = t.place;
            st.argv = t.argv;
            st.env = t.env;
            st.took = t.took;
            st.restored = t.restored ? 1 : 0;
            s.tabs.push_back(std::move(st));
        }
        for (const Link& l : links) {
            if (l.closed) continue;
            SavedLink sl;
            sl.id = l.id;
            sl.fd = l.conn.native();
            sl.unsent = std::string{l.conn.unsent()};
            sl.pending = std::string{l.in.pending()};
            sl.who = l.who;
            sl.greeted = l.greeted;
            sl.quiet = l.quiet;
            sl.places = l.places;
            sl.prompts = l.prompts;
            sl.yields = l.yields;
            sl.held = l.held;
            sl.lent = l.lent;
            sl.local = l.local;
            sl.parts = l.parts;
            sl.behind = l.behind;
            sl.first = l.early;
            sl.paced = l.paced;
            sl.from = l.from;
            sl.window = l.window;
            for (const Shown& sh : l.shown)
                sl.shown.push_back(SavedShown{.tab = static_cast<std::uint64_t>(sh.tab), .sent = sh.sent, .acked = sh.acked,
                                              .handed = sh.handed, .packs = sh.packs, .resync = sh.resync, .thin = sh.thin});
            s.links.push_back(std::move(sl));
        }
        for (const auto& [who, data] : layouts) s.layouts.push_back(SavedLayout{who, data});
        for (const pid_t g : graves) s.graves.push_back(static_cast<std::int32_t>(g));
        s.relay = relay->save(relay_fds);
        return s;
    }
    std::vector<std::intptr_t> relay_fds;   ///< what save() found the places need carried

    bool upgrade(std::string* why) {
        const auto fail = [&](std::string w) {
            note("upgrade refused: %s", w.c_str());
            refused = w;
            if (why != nullptr) *why = std::move(w);
            return false;
        };
#if MAYAG_OS_WINDOWS
        return fail("an in-place upgrade needs exec (not on Windows): the keeper upgrades when it has no tabs");
#else
        if (!listener.ok() || listener.native() < 0) return fail("this keeper is not listening");
        if (!stamp(opt.exe).ok) return fail("there is no binary at " + opt.exe);
        if (!waiting.empty()) return fail("a tab is moving to another window right now: try again");
        for (Link& l : links) {
            if (l.closed) continue;
            for (Shown& sh : l.shown) (void)send_parts(l, sh, true);   // a screen half sent: the rest of it, for the next image's socket
            (void)l.conn.flush();
            if (l.conn.passing()) return fail("a tab is being handed to a window right now: try again");
        }
        std::string blob;
        relay_fds.clear();
        try {
            wire::put_fields(blob, save());
            disk::seal(blob);   // its length and checksum: the next image resumes a whole state or none
        } catch (const std::exception& e) {
            return fail(std::string{"the state could not be written: "} + e.what());
        }
        // the state, in memory the next image reads through an inherited fd
#if MAYAG_OS_LINUX
        const int sfd = ::memfd_create("hand-keep-state", 0);
#else
        std::FILE* tf = std::tmpfile();
        const int sfd = tf != nullptr ? ::dup(::fileno(tf)) : -1;
        if (tf != nullptr) std::fclose(tf);
#endif
        if (sfd < 0) return fail(std::string{"no memory for the state: "} + std::strerror(errno));
        for (std::size_t off = 0; off < blob.size();) {
            const ssize_t n = ::write(sfd, blob.data() + off, blob.size() - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                ::close(sfd);
                return fail(std::string{"the state could not be written: "} + std::strerror(errno));
            }
            off += static_cast<std::size_t>(n);
        }
        // what must outlive this image: the listener and its lock, every link,
        // every pty and ring -- and the state
        std::vector<std::intptr_t> carry{listener.native(), listener.lock_native(), sfd};
        for (const Link& l : links)
            if (!l.closed && l.conn.native() >= 0) carry.push_back(l.conn.native());
        for (const Tab& t : tabs) {
            if (t.pty && t.pty->fd() >= 0) carry.push_back(t.pty->fd());
            if (t.ring.handle() >= 0) carry.push_back(t.ring.handle());
        }
        carry.insert(carry.end(), relay_fds.begin(), relay_fds.end());
        const auto restore = [&] {
            for (const std::intptr_t h : carry) (void)ipc::set_inherit(h, false);
            ::close(sfd);
        };
        for (const std::intptr_t h : carry)
            if (!ipc::set_inherit(h, true)) {
                restore();
                return fail("a descriptor could not be kept across exec");
            }
        // 1. the new binary must read this state -- in a process of its own,
        //    so that if it cannot, nothing here has changed
        const std::string fdarg = std::to_string(sfd);
        std::string verdict;
        if (!dry_run(fdarg, verdict)) {
            restore();
            return fail("the new binary " + verdict);
        }
        // 2. become it
        (void)disk_reap(true);   // (a write under way in a child: the next image would not know of it)
        note("upgrading in place to %s: %zu tabs, %zu links carried over", opt.exe.c_str(), tabs.size(), links.size());
        if (log != nullptr) std::fflush(log);
        const auto ran = mayag::os::exec_keeping({opt.exe, "keep", "--resume", fdarg}, {});   // (what it keeps was marked above)
        restore();
        return fail(std::string{"exec failed: "} + std::strerror(ran.error().native));
#endif
    }

#if !MAYAG_OS_WINDOWS
    /// `exe keep --verify-state FD`, bounded by kVerify: true when it read
    /// the state and could resume it.
    bool dry_run(const std::string& fdarg, std::string& verdict) {
        mayag::os::process_spec spec;
        spec.argv = {opt.exe, "keep", "--verify-state", fdarg};
        spec.stdin_from = spec.stdout_to = spec.stderr_to = mayag::os::stream_to::inherit;
        const auto id = mayag::os::start_child(spec, {.others_too = true});   // (the state, and all it speaks of)
        if (!id) {
            verdict = "could not be run";
            return false;
        }
        const auto until = Clock::now() + kVerify;
        auto st = mayag::os::reap_child(*id);
        for (; !st; st = mayag::os::reap_child(*id)) {
            if (st.error().code != std::errc::operation_would_block) {
                verdict = "vanished during its dry run";
                return false;
            }
            if (Clock::now() >= until) {
                (void)mayag::os::end_child(*id);
                verdict = "did not answer its dry run in time";
                return false;
            }
            mayag::pause_for(std::chrono::milliseconds(5));
        }
        const bool exited = st->how == mayag::os::exit_status::kind::exited;
        if (exited && st->code == 0) return true;
        if (exited && st->code == 127) verdict = "could not be run";
        else if (exited) verdict = "cannot resume this keeper (it said so: exit " + std::to_string(st->code) + ")";
        else verdict = "crashed reading this keeper's state";
        return false;
    }
#endif

    // ── the loop ───────────────────────────────────────────────────────────

    /// How long the wait may last: until the next probe, a dying tab's next
    /// reap check, or a silent link's hello deadline.
    [[nodiscard]] int wait_ms(int timeout_ms) const {
        if (busy) return 0;
        auto due = probe_at;
        const auto now = Clock::now();
        for (const Tab& t : tabs)
            if (!t.alive && !t.finished()) due = std::min(due, now + kReapPoll);
        for (const Link& l : links)
            if (!l.greeted) due = std::min(due, l.born + kGreet);
        for (const Waiting& w : waiting) due = std::min(due, w.by);
        if (!peek_waits.empty()) due = std::min(due, now + kPeekTick);
        for (const Link& l : links)
            if (l.parts && !l.closed)
                for (const Shown& s : l.shown) {
                    if (!s.thin || s.going || s.handed) continue;
                    const auto t = std::ranges::find(tabs, s.tab, &Tab::id);
                    if (t == tabs.end()) continue;
                    // (due since pump looked: at once. By the clock as it is now that one was neither
                    // done nor waited for, and it lay there until the next probe)
                    if (const auto at = history_due(s, *t); at > looked_at) due = std::min(due, at);
                }
        due = relay->due(due);
        // (rounded up: a wait that ends within the millisecond before it is due is begun again, over and over)
        const int ms = static_cast<int>(std::max<std::int64_t>(0, std::chrono::ceil<std::chrono::milliseconds>(due - now).count()));
        return timeout_ms < 0 ? ms : std::min(timeout_ms, ms);
    }

    bool step(int timeout_ms) {
        // what to wait on, and who each entry belongs to
        std::vector<ipc::Wait> ws;
        enum class Kind : std::uint8_t { accept, link_in, link_out, pty, pty_out, relay };
        std::vector<std::pair<Kind, std::size_t>> who;
        ws.push_back({listener.acceptable(), false});
        who.emplace_back(Kind::accept, 0);
        for (std::size_t i = 0; i < links.size(); ++i) {
            ws.push_back({links[i].conn.readable(), false});
            who.emplace_back(Kind::link_in, i);
            if (const auto h = links[i].conn.writable(); h != -1) {
                ws.push_back({h, true});
                who.emplace_back(Kind::link_out, i);
            }
        }
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            Tab& t = tabs[i];
            bool readable = false;
            try {
                readable = may_read(t);
            } catch (const std::exception& e) {
                note("tab %llu: %s", static_cast<unsigned long long>(t.id), e.what());
            }
            if (readable) {
                ws.push_back({pty_handle(t.pty->fd()), false});
                who.emplace_back(Kind::pty, i);
            }
#if !MAYAG_OS_WINDOWS
            if (!t.inq.empty() && t.alive && t.pty) {
                ws.push_back({t.pty->fd(), true});
                who.emplace_back(Kind::pty_out, i);
            }
#endif
        }
        std::vector<std::uint64_t> relay_tags;
        {
            const std::size_t from = ws.size();
            relay->waits(ws, relay_tags);
            for (std::size_t k = from; k < ws.size(); ++k) who.emplace_back(Kind::relay, k - from);
        }
        std::vector<char> ready;
        ipc::wait_any(ws, wait_ms(timeout_ms), ready);
        const auto turn_began = Clock::now();
        const std::uint64_t cpu_began = plat::thread_cpu_ns();
        std::array<Clock::duration, 6> spent{};   // by Kind: what the reading and serving went to
        slow_msg = {};

        for (std::size_t k = 0; k < ws.size(); ++k) {
            if (!ready[k]) continue;
            const auto [kind, i] = who[k];
            const auto item_began = Clock::now();
            try {
                switch (kind) {
                    case Kind::accept:
                        while (auto c = listener.accept()) {
                            if (links.size() >= kMaxLinks) continue;   // full: the connection is dropped
                            Link l;
                            l.id = next_link++;
                            l.conn = std::move(*c);
                            links.push_back(std::move(l));
                        }
                        break;
                    case Kind::link_in: serve(links[i]); break;
                    case Kind::link_out:
                        if (!links[i].conn.flush()) links[i].close("its socket broke");
                        break;
                    case Kind::pty: read(tabs[i]); break;
                    case Kind::pty_out: feed_input(tabs[i]); break;
                    case Kind::relay: relay->ready(relay_tags[i]); break;
                }
            } catch (const std::exception& e) {
                // one link's or one tab's trouble stays theirs
                if (kind == Kind::link_in || kind == Kind::link_out) {
                    links[i].close("serving it failed");
                    note("link %llu: %s", static_cast<unsigned long long>(links[i].id), e.what());
                } else if (kind == Kind::pty || kind == Kind::pty_out) {
                    note("tab %llu: %s", static_cast<unsigned long long>(tabs[i].id), e.what());
                } else {
                    note("places: %s", e.what());
                }
            }
            spent[static_cast<std::size_t>(kind)] += Clock::now() - item_began;
        }
        const auto now = Clock::now();
        try {
            relay->tick(now);
        } catch (const std::exception& e) {
            note("places: %s", e.what());
        }
        const auto served = Clock::now();
        for (Link& l : links)
            if (!l.greeted && now - l.born >= kGreet) l.close("it never said hello");
        for (Tab& t : tabs) bury(t, now);
        // a pty a link-less ring had stopped reading may have room again;
        // finished tabs say so after their last byte
        busy = false;
        looked_at = Clock::now();
        for (Link& l : links) {
            try {
                pump(l);
            } catch (const std::exception& e) {
                l.close("sending to it failed");
                note("link %llu: %s", static_cast<unsigned long long>(l.id), e.what());
            }
        }
        reap_links();
        settle_waiting();
        settle_peeks();
        keep_close();
        const auto pumped = Clock::now();
        if (pumped >= probe_at) {
            probe();
            if (std::exchange(titled, false)) announce();
            probe_at = Clock::now() + kProbe;
        }
        if (g_upgrade_asked.take()) {
            note("an upgrade was asked for");
            (void)upgrade(nullptr);
        }
        const auto probed = Clock::now();
        try {
            disk_tick(false);
        } catch (const std::exception& e) {
            note("disk: %s", e.what());
        }
        // One thread carries every tab to every link: a turn that takes long is
        // that long with nothing sent to anyone. Said in the log with where it
        // went, once a second at most.
        if (const auto done = Clock::now(); done - turn_began >= kSlowTurn) {
            ++slow_turns;
            if (done - slow_said >= 1s) {
                const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
                static constexpr std::array<const char*, 6> kinds{"a new link", "what a link said", "a link's backlog", "a program's output", "a program's input", "a place"};
                const std::size_t most = static_cast<std::size_t>(std::ranges::max_element(spent) - spent.begin());
                // (which message: a look at a tab, a checkpoint, an attach -- THP's type number)
                char which[48] = "";
                if (most == 1 && slow_msg >= 1ms) std::snprintf(which, sizeof which, ", %.0f of it one message of type 0x%02x", ms(slow_msg), slow_type);
                // (whose time: this thread's on a processor, or the machine's that gave the
                // processor to others -- a turn of 30 ms beside a build is not this keeper's)
                char mine[64] = "";
                if (const std::uint64_t cpu = plat::thread_cpu_ns(); cpu_began != 0 && cpu >= cpu_began)
                    std::snprintf(mine, sizeof mine, "; %.0f of it on a processor", static_cast<double>(cpu - cpu_began) / 1e6);
                note("a turn of the loop took %.0f ms: reading and serving %.0f (%s %.0f%s), sending %.0f, the probe %.0f, disk %.0f%s (%u such since the last said)", ms(done - turn_began),
                     ms(served - turn_began), kinds[most], ms(spent[most]), which, ms(pumped - served), ms(probed - pumped), ms(done - probed), mine, slow_turns);
                slow_said = done;
                slow_turns = 0;
            }
        }
        if (g_stop_asked.up()) {   // the session ends: the destructor keeps the tabs on disk
            note("asked to stop: %zu tabs kept on disk", static_cast<std::size_t>(std::ranges::count_if(tabs, [&](const Tab& t) { return keeps(t); })));
            return false;
        }
        if (!tabs.empty() || !links.empty() || relay->live() > 0) idle_since = Clock::now();
        return opt.linger_ms < 0 ||
               std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - idle_since).count() < opt.linger_ms;
    }
};

Keeper::Keeper(Options o) : p_(std::make_unique<Impl>(std::move(o))) {}
Keeper::Keeper(std::unique_ptr<Impl> p) : p_(std::move(p)) {}
Keeper::~Keeper() = default;
bool Keeper::ok() const noexcept { return p_->listener.ok(); }
bool Keeper::step(int timeout_ms) { return p_->step(timeout_ms); }
std::size_t Keeper::tabs() const noexcept { return p_->tabs.size(); }
std::size_t Keeper::links() const noexcept { return p_->links.size(); }
bool Keeper::upgrade(std::string* why) { return p_->upgrade(why); }

int Keeper::run() {
    if (!ok()) return 1;
    while (step(-1)) {}
    return 0;
}

std::unique_ptr<Keeper> Keeper::resume(int fd, std::string* why) {
    auto s = load_state(fd, why);
#if !MAYAG_OS_WINDOWS
    ::close(fd);
#endif
    if (!s) return nullptr;
    auto impl = std::make_unique<Impl>(std::move(*s));
    if (!impl->listener.ok()) {
        if (why != nullptr) *why = "the listener did not carry over";
        return nullptr;
    }
    impl->note("resumed in place: %zu tabs, %zu links", impl->tabs.size(), impl->links.size());
    return std::unique_ptr<Keeper>{new Keeper(std::move(impl))};
}

bool Keeper::verify(int fd, std::string* why) {
    auto s = load_state(fd, why);
    if (!s) return false;
#if MAYAG_OS_WINDOWS
    return false;
#else
    const auto open_fd = [](std::int64_t f) { return f >= 0 && ::fcntl(static_cast<int>(f), F_GETFD) >= 0; };
    const auto bad = [&](std::string w) {
        if (why != nullptr) *why = std::move(w);
        return false;
    };
    if (!open_fd(s->listen_fd) || !open_fd(s->lock_fd)) return bad("the listener did not carry over");
    for (const SavedLink& l : s->links)
        if (!open_fd(l.fd)) return bad("link " + std::to_string(l.id) + "'s socket did not carry over");
    for (const SavedTab& t : s->tabs) {
        if (t.pty_fd >= 0 && !open_fd(t.pty_fd)) return bad("tab " + std::to_string(t.id) + "'s pty did not carry over");
        if (t.ring_fd >= 0) {
            // map it (this process's own copy of the fd: closing it here is harmless)
            const int dup = ::fcntl(static_cast<int>(t.ring_fd), F_DUPFD_CLOEXEC, 0);
            if (dup < 0 || !Ring::adopt(dup).ok()) return bad("tab " + std::to_string(t.id) + "'s ring is not a ring");
        }
        if (!t.pack.empty()) {
            toe::term::Model m{toe::term::Config{}, toe::Extent{clamp_cols(t.cols), clamp_rows(t.rows)}};
            if (!toe::term::unpack(m, t.pack)) return bad("tab " + std::to_string(t.id) + "'s screen does not unpack");
        }
    }
    return Relay::verify(s->relay, why);
#endif
}

// ── asking a running keeper ──────────────────────────────────────────────────

std::optional<Status> status(const std::string& address, int timeout_ms) {
    const std::string addr = address.empty() ? ipc::keep_address() : address;
    ipc::Conn c = ipc::Conn::connect(addr);
    if (!c.ok() || !c.send_all(encode(Hello{.who = "hand keep --status", .caps = {std::string{ext::kCap}}}), timeout_ms)) return std::nullopt;
    Decoder<ext::Down> in;
    std::optional<Status> st;
    bool listed = false, placed = false, wants_places = false, records = true;
    const auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
    std::string buf;
    while (!listed || (wants_places && !placed)) {
        while (auto m = ext::next(in, records)) {
            if (const auto* h = std::get_if<Hello>(&*m)) {
                Status s;
                records = ext::writes_records(*h);
                s.who = h->who;
                if (const auto v = h->cap("x-hand-pid")) s.pid = static_cast<std::uint32_t>(std::strtoul(std::string{*v}.c_str(), nullptr, 10));
                if (const auto v = h->cap("x-hand-gen")) s.generation = std::strtoull(std::string{*v}.c_str(), nullptr, 10);
                if (const auto v = h->cap("x-hand-since")) s.since = std::strtoull(std::string{*v}.c_str(), nullptr, 10);
                if (const auto v = h->cap("x-hand-refused")) s.refused = std::string{*v};
                s.can_upgrade = h->cap("x-hand-upgrade").has_value();
                wants_places = h->cap(ext::kCap).has_value();   // an older keeper has none to tell
                s.does_places = wants_places;
                if (s.pid == 0) s.pid = c.peer_pid();   // an older keeper does not say: the socket does
                st = std::move(s);
            } else if (const auto* t = std::get_if<Tabs>(&*m); t && st && !listed) {
                for (const TabInfo& i : t->list)
                    st->tabs.push_back(Status::Tab{.id = i.id, .title = i.title, .cwd = i.cwd, .program = i.program, .cols = i.cols,
                                                   .rows = i.rows, .state = static_cast<std::uint8_t>(i.state), .place = i.place});
                listed = true;
            } else if (const auto* p = std::get_if<ext::Places>(&*m); p && st && !placed) {
                for (const ext::PlaceInfo& i : p->list)
                    st->places.push_back(Status::Place{.name = i.name, .detail = i.detail, .who = i.who,
                                                       .state = static_cast<std::uint8_t>(i.state), .tabs = i.tabs, .same = i.same});
                placed = true;
            }
        }
        if ((listed && (!wants_places || placed)) || in.bad()) break;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
        if (left <= 0) break;
        buf.clear();
        if (c.read_wait(buf, static_cast<int>(left)) < 0) break;
        in.feed(buf);
    }
    (void)c.send_all(encode(Bye{}), 200);
    if (!listed) return std::nullopt;
    return st;
}

bool request_upgrade(const std::string& address, std::string* why, int timeout_ms) {
    const auto fail = [&](std::string w) {
        if (why != nullptr) *why = std::move(w);
        return false;
    };
#if MAYAG_OS_WINDOWS
    (void)address;
    (void)timeout_ms;
    return fail("an in-place upgrade needs exec (not on Windows)");
#else
    const auto before = status(address);
    if (!before) return fail("no keeper is running");
    // SIGUSR2's default action ends a process: only a keeper that says it
    // handles it may be sent it -- an older one would take every tab with it
    if (!before->can_upgrade || before->pid == 0)
        return fail("this keeper predates in-place upgrades: it will be replaced once its tabs are closed");
    if (::kill(static_cast<pid_t>(before->pid), SIGUSR2) != 0) return fail(std::string{"could not signal it: "} + std::strerror(errno));
    const auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (Clock::now() < until) {
        mayag::pause_for(std::chrono::milliseconds(50));
        const auto now = status(address, 1000);
        if (!now) continue;   // between images: the socket is the same, the answer comes once it resumes
        if (now->pid == before->pid && now->generation > before->generation) return true;
        if (now->refused != before->refused && !now->refused.empty()) return fail(now->refused);
    }
    return fail("it did not come back as the next generation in time");
#endif
}

// ── `hand keep` ──────────────────────────────────────────────────────────────

namespace {

std::string age(std::uint64_t since) {
    const std::uint64_t now = unix_now();
    const std::uint64_t s = now > since ? now - since : 0;
    if (s < 60) return std::to_string(s) + "s";
    if (s < 3600) return std::to_string(s / 60) + "m";
    if (s < 86400) return std::to_string(s / 3600) + "h" + std::to_string(s % 3600 / 60) + "m";
    return std::to_string(s / 86400) + "d" + std::to_string(s % 86400 / 3600) + "h";
}

int print_status(const std::string& address) {
    const auto s = status(address);
    if (!s) {
        std::puts("no keeper is running");
        return 1;
    }
    std::printf("keeper  pid %u · %s", s->pid, s->who.c_str());
    if (s->since != 0) std::printf(" · generation %llu · up %s", static_cast<unsigned long long>(s->generation), age(s->since).c_str());
    std::printf("%s\n", s->can_upgrade ? "" : " · predates in-place upgrades");
    if (!s->refused.empty()) std::printf("        last upgrade refused: %s\n", s->refused.c_str());
    // one machine reached under two names: its tabs are listed once, under the first
    const auto twin = [&](const std::string& place) {
        const auto p = std::ranges::find_if(s->places, [&](const Status::Place& x) { return x.name == place; });
        return !place.empty() && p != s->places.end() && !p->same.empty();
    };
    std::printf("tabs    %zu\n", static_cast<std::size_t>(std::ranges::count_if(s->tabs, [&](const Status::Tab& t) { return !twin(t.place); })));
    static constexpr const char* kState[] = {"free", "shown", "ended", "restored"};
    for (const Status::Tab& t : s->tabs) {
        if (twin(t.place)) continue;
        std::printf("  %4llu  %-12s %3u×%-3u  %-5s  %s%s%s%s%s\n", static_cast<unsigned long long>(t.id), t.program.empty() ? "-" : t.program.c_str(),
                    t.cols, t.rows, t.state < 4 ? kState[t.state] : "?", t.place.empty() ? "" : t.place.c_str(), t.place.empty() ? "" : ": ",
                    t.cwd.c_str(), t.title.empty() ? "" : "  \u00B7 ", t.title.c_str());
    }
    if (!s->places.empty()) {
        static constexpr const char* kPlace[] = {"connecting", "up", "retrying", "failed"};
        std::printf("places  %zu\n", s->places.size());
        int wide = 12;
        for (const Status::Place& p : s->places) wide = std::max(wide, static_cast<int>(std::min<std::size_t>(p.name.size(), 40)));
        for (const Status::Place& p : s->places) {
            if (!p.same.empty()) {
                std::printf("  %-*s %-10s the same machine as %s\n", wide, p.name.c_str(), p.state < 4 ? kPlace[p.state] : "?", p.same.c_str());
                continue;
            }
            std::printf("  %-*s %-10s %u %s  %s%s%s\n", wide, p.name.c_str(), p.state < 4 ? kPlace[p.state] : "?", p.tabs, p.tabs == 1 ? "tab " : "tabs", p.who.c_str(),
                        p.detail.empty() || p.who.empty() ? "" : " · ", p.detail.c_str());
        }
    }
    return 0;
}

#if !MAYAG_OS_WINDOWS
/// A line from the terminal; `secret`: not echoed. nullopt: no terminal.
std::optional<std::string> ask_tty(const std::string& text, bool secret) {
    const int fd = ::open("/dev/tty", O_RDWR | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    (void)!::write(fd, text.data(), text.size());
    if (!text.empty() && text.back() != ' ') (void)!::write(fd, " ", 1);
    termios saved{};
    const bool quiet = secret && ::tcgetattr(fd, &saved) == 0;
    if (quiet) {
        termios t = saved;
        t.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        (void)::tcsetattr(fd, TCSAFLUSH, &t);
    }
    std::string line;
    char c = 0;
    while (::read(fd, &c, 1) == 1 && c != '\n') line += c;
    if (quiet) {
        (void)::tcsetattr(fd, TCSAFLUSH, &saved);
        (void)!::write(fd, "\n", 1);
    }
    ::close(fd);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}
#endif

}  // namespace

int reach(const std::string& address, const std::string& name, std::vector<std::string> argv) {
    if (argv.empty()) argv = ssh_recipe(name);
    if (!ensure(address)) {
        std::fputs("hand keep: no keeper could be started\n", stderr);
        return 1;
    }
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    std::string hello = encode(Hello{.who = "hand keep --reach", .caps = {std::string{ext::kCap}, std::string{ext::kPromptCap}}});
    encode_into(hello, ext::Reach{.name = name, .argv = std::move(argv)});
    if (!c.ok() || !c.send_all(hello)) {
        std::fputs("hand keep: the keeper is not answering\n", stderr);
        return 1;
    }
    Decoder<ext::Down> in;
    std::string buf, said;
    bool records = true;
    auto deadline = Clock::now() + 120s;
    std::optional<Clock::time_point> up_since;
    std::uint32_t tabs = 0;
    std::string who;
    for (;;) {
        while (auto m = ext::next(in, records)) {
            if (const auto* h = std::get_if<Hello>(&*m)) {
                records = ext::writes_records(*h);
                if (!h->cap(ext::kCap)) {
                    std::fputs("hand keep: this keeper predates places: it will be replaced once its tabs are closed\n", stderr);
                    return 1;
                }
            } else if (const auto* e = std::get_if<Error>(&*m); e && e->code == code::place) {
                std::fprintf(stderr, "hand keep: %s\n", e->text.c_str());
                return 1;
            } else if (const auto* p = std::get_if<ext::Places>(&*m)) {
                for (const ext::PlaceInfo& i : p->list) {
                    if (i.name != name) continue;
                    using S = ext::PlaceInfo::State;
                    if (i.state == S::up) {
                        if (!up_since) up_since = Clock::now();
                        tabs = i.tabs;
                        who = i.who;
                    } else if (i.state == S::failed) {
                        std::fprintf(stderr, "%s: could not be reached: %s\n", name.c_str(), i.detail.c_str());
                        return 1;
                    } else if (i.detail != said) {
                        said = i.detail;
                        std::fprintf(stderr, "%s: %s\n", name.c_str(), said.c_str());
                    }
                }
            } else if (const auto* q = std::get_if<ext::Prompt>(&*m); q && q->done == 0) {
#if !MAYAG_OS_WINDOWS
                const std::string text = (q->place.empty() ? std::string{} : q->place + ": ") + q->text;
                std::optional<std::string> a;
                if (q->kind == ext::Asking::notice) std::fprintf(stderr, "%s\n", text.c_str());
                else a = ask_tty(text, q->kind == ext::Asking::secret);
                if (q->kind != ext::Asking::notice)
                    (void)c.send_all(encode(ext::Answer{.id = q->id, .cancel = a ? std::uint8_t{0} : std::uint8_t{1}, .text = a.value_or("")}));
                deadline = Clock::now() + 120s;   // the user answered: ssh goes on
#endif
            }
        }
        // up: a moment for dev's list to arrive, then say what came
        if (up_since && Clock::now() - *up_since >= 300ms) {
            std::printf("%s: up · %u tab%s (%s)\n", name.c_str(), tabs, tabs == 1 ? "" : "s", who.c_str());
            (void)c.send_all(encode(Bye{}), 200);
            return 0;
        }
        if (in.bad()) return 1;
        const auto now = Clock::now();
        if (now >= deadline) {
            std::fprintf(stderr, "%s: no answer in time (it is still being tried: hand keep --status)\n", name.c_str());
            return 1;
        }
        const auto left = up_since ? 50ms : std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        buf.clear();
        if (c.read_wait(buf, static_cast<int>(left.count())) < 0) {
            std::fputs("hand keep: the keeper went away\n", stderr);
            return 1;
        }
        in.feed(buf);
    }
}

int leave(const std::string& address, const std::string& name) {
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    if (!c.ok()) {
        std::puts("no keeper is running");
        return 1;
    }
    std::string out = encode(Hello{.who = "hand keep --leave", .caps = {std::string{ext::kCap}}});
    encode_into(out, ext::Leave{.name = name});
    encode_into(out, Bye{});
    return c.send_all(out) ? 0 : 1;
}

int open(const std::string& address, std::vector<std::string> argv) {
    if (!ensure(address)) {
        std::fputs("hand keep: no keeper could be started\n", stderr);
        return 1;
    }
    ipc::Conn c = ipc::Conn::connect(address.empty() ? ipc::keep_address() : address);
    std::error_code ec;
    std::string out = encode(Hello{.who = "hand keep --open"});
    encode_into(out, Open{.req = 1, .cwd = std::filesystem::current_path(ec).string(), .argv = std::move(argv)});
    if (!c.ok() || !c.send_all(out, 2000)) {
        std::fputs("hand keep: the keeper is not answering\n", stderr);
        return 1;
    }
    Decoder<ext::Down> in;
    bool records = true;
    std::string buf;
    const auto until = Clock::now() + 10s;
    for (;;) {
        while (auto m = ext::next(in, records)) {
            if (const auto* h = std::get_if<Hello>(&*m)) records = ext::writes_records(*h);
            const auto* o = std::get_if<Opened>(&*m);
            if (o == nullptr || o->req != 1) continue;
            (void)c.send_all(encode(Bye{}), 200);
            if (o->tab == TabId::none) {
                std::fprintf(stderr, "hand keep: %s\n", o->error.c_str());
                return 1;
            }
            std::printf("tab %llu: kept until a window opens it\n", static_cast<unsigned long long>(o->tab));
            return 0;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
        buf.clear();
        if (in.bad() || left <= 0 || c.read_wait(buf, static_cast<int>(left)) < 0) {
            std::fputs("hand keep: the keeper did not open the tab\n", stderr);
            return 1;
        }
        in.feed(buf);
    }
}

int main(int argc, char** argv, std::string_view version) {
    Options o;
    bool want_status = false, want_upgrade = false, want_stdio = false, want_open = false;
    std::optional<std::string> want_reach, want_leave, want_disk;
    std::uint64_t want_end = 0;
    std::vector<std::string> via;
    int resume_fd = -1, verify_fd = -1;
    for (int i = 0; i < argc; ++i) {
        const std::string_view a{argv[i]};
        if (a == "--address" && i + 1 < argc) o.address = argv[++i];
        else if (a == "--linger" && i + 1 < argc) o.linger_ms = std::atoi(argv[++i]);
        else if (a == "--status") want_status = true;
        else if (a == "--upgrade") want_upgrade = true;
        else if (a == "--stdio") want_stdio = true;
        else if (a == "--reach" && i + 1 < argc) want_reach = argv[++i];
        else if (a == "--leave" && i + 1 < argc) want_leave = argv[++i];
        else if (a == "--end" && i + 1 < argc) want_end = std::strtoull(argv[++i], nullptr, 10);   // a tab, by its id in --status
        else if (a == "--open") want_open = true;
        else if (a == "--" && want_open) {   // what runs in it (default: the shell)
            via.assign(argv + i + 1, argv + argc);
            break;
        }
        else if (a == "--" && want_reach) {   // the command that reaches it (default: ssh)
            via.assign(argv + i + 1, argv + argc);
            break;
        }
        else if (a == "--resume" && i + 1 < argc) resume_fd = std::atoi(argv[++i]);
        else if (a == "--verify-state" && i + 1 < argc) verify_fd = std::atoi(argv[++i]);
        else if (a == "--no-auto-upgrade") o.auto_upgrade = false;
        else if (a == "--exe" && i + 1 < argc) o.exe = argv[++i];   // what to upgrade to (tests; a package's stable path)
        else if (a == "--disk" && i + 1 < argc) want_disk = argv[++i];   // where its tabs are kept (as HAND_KEEP_DISK; tests)
        else if (a == "--sync" && i + 2 < argc) {
            // what a keeper's child becomes for the wait for the disk (disk_fork):
            // the file it wrote, synced, then in its place
            return disk::commit(argv[i + 1], argv[i + 2]) ? kSynced : 1;
        }
    }
    // the keeper a window started here would have (cli/env.cpp)
    if (const char* v = std::getenv("HAND_KEEP_ADDRESS"); v != nullptr && o.address.empty()) o.address = v;
    if (want_status) return print_status(o.address);
    if (want_stdio) return bridge(o.address);
    if (want_reach) return reach(o.address, *want_reach, std::move(via));
    if (want_leave) return leave(o.address, *want_leave);
    if (want_end != 0) {
        const auto st = status(o.address);
        if (!st || std::ranges::none_of(st->tabs, [&](const Status::Tab& t) { return t.id == want_end; })) {
            std::fprintf(stderr, "hand keep --end: no tab %llu (hand keep --status lists them)\n", static_cast<unsigned long long>(want_end));
            return 1;
        }
        return kept::end_tab(o.address, want_end) ? 0 : 1;
    }
    if (want_open) return open(o.address, std::move(via));
    g_version = std::string{version};
    if (want_upgrade) {
        std::string why;
        const auto before = status(o.address);
        if (!request_upgrade(o.address, &why)) {
            std::fprintf(stderr, "hand keep: not upgraded: %s\n", why.c_str());
            return 1;
        }
        const auto after = status(o.address);
        std::printf("upgraded in place: pid %u, generation %llu -> %llu, %zu tabs kept (%s)\n", after ? after->pid : 0,
                    static_cast<unsigned long long>(before ? before->generation : 0),
                    static_cast<unsigned long long>(after ? after->generation : 0), after ? after->tabs.size() : 0,
                    after ? after->who.c_str() : "?");
        return 0;
    }
    if (verify_fd >= 0) {
        std::string why;
        if (Keeper::verify(verify_fd, &why)) return 0;
        std::fprintf(stderr, "hand keep --verify-state: %s\n", why.c_str());
        return 3;
    }
#if !MAYAG_OS_WINDOWS
    std::signal(SIGPIPE, SIG_IGN);   // a window that vanished mid-write is a closed link, not a death
    std::signal(SIGHUP, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = on_usr2;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;   // no SA_RESTART: the wait returns, the loop sees the flag
    (void)::sigaction(SIGUSR2, &sa, nullptr);
    // the session ends, the machine shuts down: keep the tabs on disk, then go
    sa.sa_handler = on_term;
    (void)::sigaction(SIGTERM, &sa, nullptr);
    (void)::sigaction(SIGINT, &sa, nullptr);
#endif
    if (resume_fd >= 0) {
        std::string why;
        auto k = Keeper::resume(resume_fd, &why);
        if (!k) {
            std::fprintf(stderr, "hand keep --resume: %s\n", why.c_str());
            return 1;
        }
        return k->run();
    }
    if (!version.empty()) o.who = "hand " + std::string{version};
    if (const char* v = std::getenv("HAND_KEEP_AUTO_UPGRADE"); v == nullptr || std::string_view{v} != "0") o.auto_upgrade = true;
    o.notify = notify_wanted();
    o.second = second_wanted();
    o.alone = true;
    if (const char* v = std::getenv("HAND_KEEP_REMEMBER"); v != nullptr && std::string_view{v} == "0") o.remember = false;
    for (int i = 0; i < argc; ++i)
        if (const std::string_view a{argv[i]}; a == "--no-auto-upgrade") o.auto_upgrade = false;
        else if (a == "--one-link") o.second = false;   // (as HAND_KEEP_SECOND=0)
    if (o.log.empty()) {
        const std::string addr = o.address.empty() ? ipc::keep_address() : o.address;
        if (!addr.empty()) o.log = addr + ".log";
    }
    // THP §6.1: HAND_KEEP_DISK=<folder> keeps them there, =0 nowhere
    if (want_disk)
        o.disk = *want_disk == "0" ? std::string{} : *want_disk;
    else if (const char* v = std::getenv("HAND_KEEP_DISK"); v != nullptr && *v != '\0')
        o.disk = std::string_view{v} == "0" ? std::string{} : std::string{v};
    else
        o.disk = disk::folder_for(o.address.empty() ? ipc::keep_address() : o.address, ipc::keep_address());
    Keeper k{std::move(o)};
    if (!k.ok()) return 0;   // another keeper serves this user: nothing to do
    return k.run();
}

bool ensure(const std::string& address) {
    const std::string addr = address.empty() ? ipc::keep_address() : address;
    if (addr.empty()) return false;
    if (ipc::Conn::connect(addr).ok()) return true;
    std::vector<std::string> argv{self_exe(), "keep"};
    if (!address.empty()) {
        argv.emplace_back("--address");
        argv.push_back(address);
    }
    spawn_detached(argv);
    for (int i = 0; i < 100; ++i) {   // up in ~10 ms; give it 2 s on a loaded machine
        mayag::pause_for(std::chrono::milliseconds(20));
        if (ipc::Conn::connect(addr).ok()) return true;
    }
    return false;
}

}  // namespace hand::keep

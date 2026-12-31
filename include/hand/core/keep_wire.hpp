#pragma once
// hand::keep wire -- hand's own THP extension, `x-hand-place` (THP §3 rule 4:
// types 0x80+, used once both sides list the name in caps).
//
// THP itself carries tabs. What it leaves to the terminal is how a host is
// REACHED: that is policy (ssh, its options, a password) and stays hand's.
// The keeper relays places (THP §11); these messages are how a window asks
// for one, sees how it is going, and answers ssh's questions on its behalf:
//
//   reach   T->H  reach place `name` by running `argv` (its stdio speaks THP),
//                 or retry it now; argv empty: the recipe it already has
//   leave   T->H  drop the link to `name` (dev's tabs live on, on dev)
//   places  H->T  every place and how it is: sent after hello, and on change
//   ask     T->H  ssh's askpass (`hand` run as SSH_ASKPASS): a question for
//                 the user about place `place`
//   prompt  H->T  ...passed to every window that lists x-hand-place
//   answer  <->   a window's answer (T->H); the keeper's to askpass (H->T)
//   take    T->H  the attach of `tab` that follows is the user's word: a window
//                 that has the tab is asked for it (yield) instead of the
//                 attach being refused. Of a relayed tab: show it here again,
//                 a window on another machine took it (`elsewhere`)
//   yield   H->T  tab `tab` is wanted by a window on another machine: whoever
//                 has it lets go (detach). Told to links listing x-hand-yield
//   lent    H->T  the tabs of this machine that only a link from elsewhere
//                 shows (another computer's keeper), by name, so a window
//                 here can have them back: after hello and on change, to
//                 links listing x-hand-yield
//   named   T->H  the title of `tab`, from the window that reads its output (a
//                 tab handed to a window is read by nobody else): the keeper
//                 lists it by that name, for every other window and computer.
//                 To a keeper that lists x-hand-title; of a relayed tab it is
//                 passed on to the tab's place
//   peek    T->H  a look at `tab`: its screen as it is now, unless it is still as
//                 the asker has it (`have`) -- then, with `wait`, held until it
//                 changes. Nothing is attached, resized or taken (x-hand-peek)
//   peeked  H->T  ...the answer: the screen alone as a toe pack, `same`, or none
//                 and why. Of a relayed tab, its place's answer passed on
//   part    H->T  what the data of `tab`'s next snapshot begins with: a screen
//                 with its history goes in parts, other tabs' output between
//                 them; `thin`: it is the screen alone (a skip ahead), and the
//                 whole follows. To a terminal that lists x-hand-parts
//
// Kept in hand, not toe: a THP host that is not hand never sees them.

#include <toe/thp/thp.hpp>

#include <cstdint>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace hand::keep::ext {

namespace thp = toe::thp;

inline constexpr std::string_view kCap = "x-hand-place";
/// A link that lists it is told ssh's questions (prompt) and may answer them.
inline constexpr std::string_view kPromptCap = "x-hand-prompt";
/// A link that lists it is told of a tab wanted elsewhere (yield) and lets go
/// of it; a keeper that lists it asks (a take of a tab a window has).
inline constexpr std::string_view kYieldCap = "x-hand-yield";
/// A link that lists it holds tabs for a window that lets go when asked (the
/// window hears `yield` on another link of its own). A tab held by a link
/// that does not list it is never asked for: its take is refused at once,
/// not after the wait.
inline constexpr std::string_view kHeldCap = "x-hand-held";
/// A link that lists it is told `lent` and nothing else of the yield
/// extension: another machine's keeper, which says by it where a tab it
/// lists as shown is shown.
inline constexpr std::string_view kLentCap = "x-hand-lent";
/// A keeper that lists it takes `named`.
inline constexpr std::string_view kTitleCap = "x-hand-title";
/// A keeper that lists it answers `peek`: a tab's screen as it is now, for a
/// window that only looks (the tabs page's preview). Nothing is attached,
/// taken, resized or asked of the window that shows it.
inline constexpr std::string_view kPeekCap = "x-hand-peek";
/// A keeper that lists it knows what size each byte of a tab was drawn for:
/// an attach resumes by offset (attach.have) only when nothing since was
/// drawn for another size, and gets a snapshot at the size it asked otherwise.
/// One that does not list it is asked for a snapshot whenever another window
/// had the tab meanwhile.
inline constexpr std::string_view kSizedCap = "x-hand-sized";
/// A terminal that lists it takes a snapshot in pieces (`part`s, then the
/// snapshot with the last of it), and a snapshot of the screen alone when it
/// is skipped ahead (the whole follows once it has caught up): another
/// machine's keeper, whose every tab comes through the one link.
inline constexpr std::string_view kPartsCap = "x-hand-parts";
/// A terminal that lists it (with x-hand-parts) is given a tab's screen first --
/// with the newest lines above it, a `thin` snapshot -- and all of its history
/// behind it, the tab's output going on meanwhile: `part`s with `thin` 2, then the
/// snapshot with the last of it, whose `at` is where the output stood when the
/// first of them was sent. It goes under what is shown: what was printed since
/// `at` is on top of it, and the stream goes on from where it was. For a phone:
/// ten thousand lines are megabytes, and what is looked at is the last fifty.
inline constexpr std::string_view kBehindCap = "x-hand-behind";
/// Another machine's keeper that lists it (with x-hand-parts) is given a tab it
/// opens as it is given one skipped ahead: the screen first, `thin`, then the
/// whole in its place. (One that does not took a `thin` for a flood, always.)
inline constexpr std::string_view kFirstCap = "x-hand-first";
/// `x-hand-window=<bytes>`, beside THP's `window=`: what a terminal takes
/// unacked of a tab from a host that holds what is on the link's way to what
/// the link carries (a keeper, of a link that answers `ping`: it marks its
/// stream and counts the answers). Such a host puts no more in front of
/// another tab's key whatever the window is, so this one is as much as the
/// terminal can hold; `window=` stays what keeps a flood off that key with a
/// host that does not measure -- and is all a round trip lets through: 128 KiB
/// a trip is 640 KB/s at 200 ms, on any link.
inline constexpr std::string_view kPacedWindowCap = "x-hand-window";

enum class Ext : std::uint8_t { reach = 0x80, leave = 0x81, places = 0x82, ask = 0x83, prompt = 0x84, answer = 0x85, take = 0x86, yield = 0x87, lent = 0x88, named = 0x89, peek = 0x8a, peeked = 0x8b, part = 0x8c };
constexpr thp::Type type_of(Ext e) { return static_cast<thp::Type>(e); }

struct Reach {
    static constexpr thp::Type type = type_of(Ext::reach);
    std::string name;                ///< how the user calls it: "dev"
    std::vector<std::string> argv;   ///< e.g. ssh -T dev -- hand keep --stdio
    auto fields(this auto& s) { return std::tie(s.name, s.argv); }
    friend bool operator==(const Reach&, const Reach&) = default;
};
struct Leave {
    static constexpr thp::Type type = type_of(Ext::leave);
    std::string name;
    auto fields(this auto& s) { return std::tie(s.name); }
    friend bool operator==(const Leave&, const Leave&) = default;
};
/// A tab at a place that a window there (or on a third machine) shows, and
/// that a take would bring here.
struct OpenTab {
    std::uint64_t tab = 0;      ///< this keeper's id of it
    std::string title, cwd, program;
    std::string by;             ///< the computer whose window shows it, as that computer names itself ("": a window of the place itself, or not said)
    auto fields(this auto& s) { return std::tie(s.tab, s.title, s.cwd, s.program, s.by); }
    friend bool operator==(const OpenTab&, const OpenTab&) = default;
};
struct PlaceInfo {
    enum class State : std::uint8_t {
        connecting = 0,   ///< the command runs; no hello yet
        up = 1,
        retrying = 2,     ///< it was up and dropped: trying again (`detail` says when)
        failed = 3,       ///< it never came up (`detail`: ssh's last words); a reach retries
    };
    std::string name;
    State state = State::connecting;
    std::string detail;
    std::uint32_t tabs = 0;     ///< its tabs this keeper relays
    std::string who;            ///< the far host's software ("hand 0.5.0"), once up
    /// This keeper's tabs there that a window on another machine shows now
    /// (THP Error 5 came, "taken by another window"): no longer followed here.
    std::vector<std::uint64_t> elsewhere;
    std::uint32_t rtt_ms = 0;   ///< the link's round trip (THP ping), once up; 0: not known
    std::uint32_t lost = 0;     ///< key bytes that never arrived across drops, so far (THP took): a window says each rise
    std::vector<OpenTab> open;  ///< the tabs of `elsewhere`, by name -- empty when that keeper cannot be asked for them (no x-hand-yield)
    std::string same;           ///< the place that is this very keeper (one machine, two names) and speaks for it: its tabs are listed there
    /// A tab asked for there and not had: the window that shows it kept it. Which (this
    /// keeper's id), in that keeper's words why, and how many times so far (it rises with
    /// each: a window says each one once).
    std::uint64_t refused_tab = 0;
    std::string refused;
    std::uint32_t refusals = 0;
    /// Whose its tabs are, for who hears of them by more than one way (a phone linked
    /// to this computer and to that one): THP's `instance` of the keeper that runs
    /// them ("": not known), and each tab by this keeper's id and by that one's.
    std::string instance;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> runs;
    auto fields(this auto& s) { return std::tie(s.name, s.state, s.detail, s.tabs, s.who, s.elsewhere, s.rtt_ms, s.lost, s.open, s.same, s.refused_tab, s.refused, s.refusals, s.instance, s.runs); }
    friend bool operator==(const PlaceInfo&, const PlaceInfo&) = default;
};
struct Places {
    static constexpr thp::Type type = type_of(Ext::places);
    std::vector<PlaceInfo> list;
    auto fields(this auto& s) { return std::tie(s.list); }
    friend bool operator==(const Places&, const Places&) = default;
};
/// What kind of answer a question wants.
enum class Asking : std::uint8_t {
    secret = 0,    ///< a password, a passphrase, a code: never echoed
    visible = 1,   ///< a user name, anything else
    confirm = 2,   ///< yes or no (a new host key)
    notice = 3,    ///< nothing: only to be read (SSH_ASKPASS_PROMPT=none)
};
struct Ask {
    static constexpr thp::Type type = type_of(Ext::ask);
    std::uint32_t id = 0;
    std::string place, text;
    Asking kind = Asking::secret;
    /// Nobody is to be asked: answered with what the keeper was given for
    /// these words before and saw let ssh in, or not at all (a place's
    /// second link, made while the user does something else).
    std::uint8_t quiet = 0;
    auto fields(this auto& s) { return std::tie(s.id, s.place, s.text, s.kind, s.quiet); }
    friend bool operator==(const Ask&, const Ask&) = default;
};
struct Prompt {
    static constexpr thp::Type type = type_of(Ext::prompt);
    std::uint32_t id = 0;            ///< the keeper's: answer with it
    std::string place, text;
    Asking kind = Asking::secret;
    std::uint8_t done = 0;           ///< 1: answered elsewhere (or withdrawn): put it away
    auto fields(this auto& s) { return std::tie(s.id, s.place, s.text, s.kind, s.done); }
    friend bool operator==(const Prompt&, const Prompt&) = default;
};
struct Answer {
    static constexpr thp::Type type = type_of(Ext::answer);
    std::uint32_t id = 0;
    std::uint8_t cancel = 0;
    std::string text;
    auto fields(this auto& s) { return std::tie(s.id, s.cancel, s.text); }
    friend bool operator==(const Answer&, const Answer&) = default;
};
struct Take {
    static constexpr thp::Type type = type_of(Ext::take);
    std::uint64_t tab = 0;           ///< the keeper's id of it
    auto fields(this auto& s) { return std::tie(s.tab); }
    friend bool operator==(const Take&, const Take&) = default;
};
struct Yield {
    static constexpr thp::Type type = type_of(Ext::yield);
    std::uint64_t tab = 0;
    std::string by;                  ///< the computer that asks, as it names itself ("": not said)
    auto fields(this auto& s) { return std::tie(s.tab, s.by); }
    friend bool operator==(const Yield&, const Yield&) = default;
};
struct Lent {
    static constexpr thp::Type type = type_of(Ext::lent);
    std::vector<OpenTab> list;
    auto fields(this auto& s) { return std::tie(s.list); }
    friend bool operator==(const Lent&, const Lent&) = default;
};
struct Named {
    static constexpr thp::Type type = type_of(Ext::named);
    std::uint64_t tab = 0;           ///< the keeper's id of it
    std::string title;
    auto fields(this auto& s) { return std::tie(s.tab, s.title); }
    friend bool operator==(const Named&, const Named&) = default;
};
/// T->H: the screen of `tab` as it is now, unless it is still as at `have`.
/// `wait` 1: if it is, the answer is held until it changes (or for a second or
/// two, then `same`) -- a watcher asks once per change and never polls.
struct Peek {
    static constexpr thp::Type type = type_of(Ext::peek);
    std::uint32_t req = 0;
    std::uint64_t tab = 0;                 ///< the keeper's id of it
    std::uint64_t have = thp::kNothing;    ///< the `at` of the screen the asker holds
    std::uint8_t wait = 0;
    auto fields(this auto& s) { return std::tie(s.req, s.tab, s.have, s.wait); }
    friend bool operator==(const Peek&, const Peek&) = default;
};
/// H->T: the answer. The screen alone (no history) as a toe pack: a few KB.
struct Peeked {
    static constexpr thp::Type type = type_of(Ext::peeked);
    enum class State : std::uint8_t { screen = 0, same = 1, none = 2 };   ///< none: `why` (no such tab, its place cannot say)
    std::uint32_t req = 0;
    std::uint64_t tab = 0;
    State state = State::none;
    std::uint64_t at = 0;                  ///< where the tab's output stood for this screen
    std::uint16_t cols = 0, rows = 0;
    std::string why;
    thp::Bytes data;
    auto fields(this auto& s) { return std::tie(s.req, s.tab, s.state, s.at, s.cols, s.rows, s.why, s.data); }
    friend bool operator==(const Peeked&, const Peeked&) = default;
};
/// H->T, before a `snapshot` of `tab`: what its data begins with. A screen with
/// its history is megabytes, and one frame of that is in front of every other
/// tab's next byte for as long as the link takes to carry it; in parts, the
/// other tabs' output goes between them. `first` 1 starts over (parts of a
/// snapshot never finished are forgotten). `thin` 1: the snapshot is the
/// screen without the history above it -- the terminal was skipped ahead (THP
/// §7), and the whole follows once it has caught up; a terminal that loses the
/// link before then asks for the whole (attach with no `have`). `thin` 2: the
/// history of a screen that is there already (kBehindCap).
struct Part {
    static constexpr thp::Type type = type_of(Ext::part);
    std::uint64_t tab = 0;
    std::uint8_t first = 0, thin = 0;
    thp::Bytes data;
    auto fields(this auto& s) { return std::tie(s.tab, s.first, s.thin, s.data); }
    friend bool operator==(const Part&, const Part&) = default;
};

// ── the keeper's message sets: THP's own, then the extension ───────────────

template <class A, class... B> struct cat;
template <class... A, class... B>
struct cat<std::variant<A...>, B...> {
    using type = std::variant<A..., B...>;
};

/// Terminal -> keeper.
using Up = cat<thp::Up, Reach, Leave, Ask, Answer, Take, Named, Peek>::type;
/// Keeper -> terminal.
using Down = cat<thp::Down, Places, Prompt, Answer, Yield, Lent, Peeked, Part>::type;

static_assert(thp::wire::set_ok<Up>::value, "keep Up: well-formed, each type once");
static_assert(thp::wire::set_ok<Down>::value, "keep Down: well-formed, each type once");

// ── an older keeper ───────────────────────────────────────────────────────────────────
// Keepers from before THP's `rec` (their hello has no `instance` cap) sent
// each TabInfo as bare fields. One may still be running -- it keeps its tabs
// until they close -- so a new window reads its list the old way.

/// Does this keeper's hello say it writes records with their length?
inline bool writes_records(const thp::Hello& h) { return h.cap("instance").has_value(); }

inline thp::Tabs tabs_v1(std::string_view body) {
    thp::Tabs out;
    thp::wire::Reader r{body};
    std::uint32_t n = 0;
    r.get(n);
    for (std::uint32_t i = 0; i < n && r.ok() && r.left() > 0; ++i) {
        thp::TabInfo t;
        r.get(t.id);
        r.get(t.title);
        r.get(t.cwd);
        r.get(t.program);
        r.get(t.cols);
        r.get(t.rows);
        r.get(t.state);
        r.get(t.at);
        if (r.ok()) out.list.push_back(std::move(t));
    }
    return out;
}

/// The next message, reading `tabs` the old way for an older keeper.
template <class Set>
std::optional<Set> next(thp::Decoder<Set>& in, bool records) {
    while (auto f = in.raw()) {
        if (!records && f->type == thp::Type::tabs) return Set{tabs_v1(f->body)};
        if (auto m = thp::decode<Set>(*f)) return m;
    }
    return std::nullopt;
}

}  // namespace hand::keep::ext

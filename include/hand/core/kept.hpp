#pragma once
// hand::kept — a window's side of keeper tabs (THP over ipc, handoff, §2.3).
//
// A kept tab's program runs in the keeper (core/keep.hpp), so it outlives
// the window. On this machine the keeper hands the window the pty itself:
// the window reads and writes it exactly as its own (no hop, no copy),
// tees what it reads into the ring the keeper shares, and talks THP only
// for what the pty cannot carry -- size, checkpoints, end. So:
//
//   open / attach   one link per tab: hello, open?, attach{handoff} -> Taken
//   Pty(adopt)      the window's Pty over the handed handles (core/pty.hpp)
//   ~Pty            detach: the keeper reads again, the program lives on
//   Pty::end        ...unless the tab was closed: then the program ends
//
// The slots below are the links, by number, for Pty (which must stay a
// plain Sync value: jaal checks it field by field).

#include <hand/core/pty.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <map>

namespace hand::kept {

struct Want {
    std::string address;      ///< "" = this user's keeper (started if need be)
    bool ephemeral = false;   ///< a spare: ends with this window unless claimed
    std::string place;        ///< "": this computer; else a place the keeper reaches ("dev")
    bool ask = false;         ///< attach: the user asked for this very tab -- a window that has it is asked to let go
};

/// A keeper tab, taken by this window.
struct Taken {
    std::uint64_t tab = 0;
    PtyAdopt pty;
    /// The screen to start from, when the ring no longer reaches `have`:
    /// a toe pack as of offset `pack_at` (the prelude continues from it).
    std::string pack;
    std::uint64_t pack_at = 0;
};

/// Start `spec` as a new keeper tab and take it. nullopt: no keeper could
/// be had, or it could not start the program (`why` says which).
[[nodiscard]] std::optional<Taken> open(const PtySpec& spec, const Want& w = {}, std::string* why = nullptr);
/// Take tab `tab`, which this window last showed up to offset `have`
/// (kNothing: shows nothing yet).
[[nodiscard]] std::optional<Taken> attach(std::uint64_t tab, int cols, int rows, std::uint64_t have,
                                          const Want& w = {}, std::string* why = nullptr);
inline constexpr std::uint64_t kNothing = ~std::uint64_t{0};

/// A tab the keeper holds.
struct Row {
    std::uint64_t id = 0;
    std::string title, cwd, program;
    int cols = 0, rows = 0;
    bool shown = false;   ///< another window has it
    bool restored = false;   ///< back from the keeper's disk: its program starts again when shown
    std::uint64_t at = 0;
    std::string place;    ///< "": this computer; else where it runs ("dev")
};
/// The keeper's tabs, without starting one (none running: empty).
/// `layouts`: the windows' layouts the keeper holds, by who saved them.
[[nodiscard]] std::vector<Row> list(const std::string& address = {}, std::map<std::string, std::string>* layouts = nullptr);
/// Keep `data` in the keeper as `who`'s layout (THP layout): the next
/// window reads it with list(). False: not sent.
bool save_layout(const std::string& address, const std::string& who, const std::string& data);

/// Have the keeper reach place `place` by `argv` (keep::ssh_recipe) and wait
/// until it is up (true) or has failed (`why`: ssh's last words). Asks no
/// questions: give ssh BatchMode, a password host is reached with
/// `hand keep --reach` on a terminal. Up already: true at once.
[[nodiscard]] bool reach(const std::string& place, const std::vector<std::string>& argv, const Want& w = {},
                         std::string* why = nullptr, int timeout_ms = 25000);

/// The keeper beside the one at `address` ("" = this user's): where tabs
/// on other machines go while that one is from a hand older than places --
/// it cannot be upgraded in place, and its tabs keep it running.
[[nodiscard]] std::string beside(const std::string& address = {});
/// The keeper that keeps tabs on other machines for the one at `address`:
/// that one (started if need be), or, when it is too old for places, the one
/// beside it. nullopt when neither can be had (`why` says why).
[[nodiscard]] std::optional<std::string> places_address(const std::string& address = {}, std::string* why = nullptr);

/// A place this machine's keepers reach, as they last said (x-hand-place).
struct PlaceNow {
    enum class State : std::uint8_t { connecting = 0, up = 1, retrying = 2, failed = 3 };
    std::string name;
    State state = State::connecting;
    std::string detail;       ///< why it is not up (ssh's last words), without the schedule
    int retry_in_ms = -1;     ///< retrying: when the keeper tries next, as it said (-1: not said)
    std::uint32_t tabs = 0;   ///< its tabs kept there, relayed here
    std::string who;          ///< the far keeper's software, once up
    std::string address;      ///< the keeper that said so (as a tab's Session::kept_address has it)
    std::vector<std::uint64_t> elsewhere;   ///< its tabs there a window on another machine took (not followed here)
    std::uint32_t rtt_ms = 0;               ///< the link's round trip (THP ping); 0: not known
    std::uint32_t lost = 0;                 ///< key bytes typed as its link dropped that never arrived, so far (THP took)
    /// The tabs of `elsewhere` that could be brought here, by name (empty: that keeper cannot be asked).
    struct Open {
        std::uint64_t tab = 0;
        std::string title, cwd, program;
        std::string by;   ///< the computer whose window shows it, as it names itself ("": a window of the place itself, or not said)
        friend bool operator==(const Open&, const Open&) = default;
    };
    std::vector<Open> open;
    std::string same;   ///< the place that is this same machine and speaks for it ("": none): its tabs are listed there
    std::uint64_t refused_tab = 0;   ///< a tab asked for there and not had (the window that shows it kept it)...
    std::string refused;             ///< ...why, in that machine's words...
    std::uint32_t refusals = 0;      ///< ...and how many times so far
    friend bool operator==(const PlaceNow&, const PlaceNow&) = default;
};
/// ssh asking something on a place's behalf (its askpass, through the
/// keeper): a password, a passphrase, a code, a new host key's yes.
struct Question {
    enum class Kind : std::uint8_t { secret = 0, visible = 1, confirm = 2, notice = 3 };
    std::string address;      ///< the keeper asking (answer there)
    std::uint32_t id = 0;     ///< its id for it
    std::string place;        ///< "dev"
    std::string text;         ///< ssh's own words ("ayush@dev's password: "); may hold newlines
    Kind kind = Kind::secret;
    bool done = false;        ///< answered (by any window) or withdrawn: put it away
    friend bool operator==(const Question&, const Question&) = default;
};
/// Follow the places of the keeper at `address` and the one beside it: `on`
/// gets every place whenever any changes (and once, at first word). Starts
/// no keeper; one that comes later is found (polled every second), one that
/// goes takes its places with it. Returns once `stop()` says so (checked
/// every ~100 ms). With `asked`, the link also hears ssh's questions (each
/// open one at first word, then as they come and go; a keeper that goes
/// takes its questions with it, said as done). With `listed`, each keeper's
/// tabs as it lists them (its address as a tab's kept_address has it), at
/// first word and whenever they change; a keeper that goes lists none.
void watch_places(const std::string& address, const std::function<bool()>& stop,
                  const std::function<void(std::vector<PlaceNow>)>& on,
                  const std::function<void(Question)>& asked = {},
                  const std::function<void(const std::string&, std::vector<Row>)>& listed = {});
/// Answer question `id` of the keeper at `address` (`cancel`: ssh hears
/// no). The first answer wins; a late one is dropped. False: not sent.
bool answer(const std::string& address, std::uint32_t id, const std::string& text, bool cancel);
/// Ask the keeper that reaches `place` (of `address` and the one beside it)
/// to try it again now. False: no keeper knows it.
bool retry_place(const std::string& address, const std::string& place);
/// ...and to drop its link to it, and forget it: its tabs run on there, and
/// are listed here no more.
void leave_place(const std::string& address, const std::string& place);
/// Follow relayed tab `tab` of the keeper at `address` here again: a window
/// on another machine took it (PlaceNow::elsewhere). False: not sent.
bool take_back(const std::string& address, std::uint64_t tab);
/// End tab `tab` of the keeper at `address`, wherever it runs and whoever shows
/// it: its program is hung up (a tab at a place: there). False: not sent.
bool end_tab(const std::string& address, std::uint64_t tab);
/// Follow what the keeper at `address` says of this window's own tabs:
/// `wanted(tab, by)` -- a window on another machine (`by`: its computer's
/// name, "" when not said) asks for one (let go of it,
/// if it is this window's); `gone(tab)` -- one so asked for has ended since;
/// `lent(tabs)` -- the tabs there that only another computer shows now.
/// `wait(h, ms)` sleeps until `h` is readable (-1: nothing to read) or `ms`
/// passed (-1: no limit); false: stop, and this returns.
void watch_wanted(const std::string& address, const std::function<bool(std::intptr_t h, int ms)>& wait,
                  const std::function<void(std::uint64_t, std::string)>& wanted, const std::function<void(std::uint64_t)>& gone,
                  const std::function<void(std::vector<PlaceNow::Open>)>& lent);

/// A look at a tab without taking it (ext peek): its screen alone, as a toe
/// pack, as of offset `at`. `pack` empty: there is none to show, and `why`.
struct Look {
    std::uint64_t at = 0;
    int cols = 0, rows = 0;
    std::string pack;
    std::string why;
};
/// Follow tab `tab` of the keeper at `address` until told to stop: `on` with
/// its screen at once and each time it changed since. Each look is held by the
/// keeper until the screen changes (ext Peek.wait): one request per change, at
/// most ~30 a second, none while the tab is still. `every_ms`: how often a
/// keeper that cannot hold a look is asked. `wait` as watch_wanted's.
void watch_peek(const std::string& address, std::uint64_t tab, const std::function<bool(std::intptr_t h, int ms)>& wait,
                const std::function<void(Look)>& on, int every_ms = 320);

/// A glance at every tab the keeper at `address` lists, until told to stop: `on(tab, look)`
/// with each one's screen once, and again whenever it has printed since -- all of them
/// asked every `every_ms`, one at a time (a tab that stayed as it was answers in a few
/// bytes). What the tabs page says of each tab on its row. A tab with no screen to show
/// (its link is down, its keeper is older) is told once, with `why`. `wait` as watch_wanted's.
void watch_glances(const std::string& address, const std::function<bool(std::intptr_t h, int ms)>& wait,
                   const std::function<void(std::uint64_t tab, Look)>& on, int every_ms = 1000);

// ── for Pty (by slot) ───────────────────────────────────────────────────────
[[nodiscard]] std::string prelude(int slot);
void tee(int slot, std::string_view bytes);
[[nodiscard]] std::uint64_t origin(int slot);
/// False: skipped, an earlier one is still on its way (send it again later).
[[nodiscard]] bool checkpoint(int slot, std::uint64_t at, std::string pack);
/// What the tab's program calls it now: the keeper lists it by that name for
/// every other window (it reads none of a handed tab's output itself). Queued,
/// never a wait; nothing to a keeper that takes no titles, or one told the same.
void name(int slot, std::string title);
/// False: the keeper is gone, nobody was told.
[[nodiscard]] bool resize(int slot, int cols, int rows, int px_w, int px_h);
/// What is queued for the keeper, as far as its socket takes it now. False: some still waits.
bool flush(int slot);
/// Wait until the keeper has taken all that is queued for it. A checkpoint is
/// megabytes, a socket holds a fraction of one: the rest, left for the next
/// post, held up every size behind it (a tab stayed at its old width for
/// minutes after the window grew). Off the UI thread and the world lane.
/// Gives up once the keeper has taken nothing for `patience`.
void drain(int slot, std::chrono::milliseconds patience);
void end(int slot);
void claim(int slot);
/// The program's exit code if the keeper has said, else -1.
[[nodiscard]] int code(int slot);
/// The window lets go: detach (or end, after end()), and the slot is free.
void release(int slot);

}  // namespace hand::kept

#pragma once
// hand::keep::Relay -- the keeper's places (THP §11; docs/design/persistent-tabs.md §7).
//
// A place is another THP host -- dev's keeper -- reached by a command whose
// stdio speaks THP: `ssh -T dev hand keep --stdio`. Its tabs become THIS
// keeper's tabs, so a window shows them exactly as it shows local ones:
//
//   upstream (dev)  ── THP over ssh ──  Relay  ── a socket per tab ──  the keeper's Tab
//
// Each relayed tab gets a socket pair. The keeper holds one end as the tab's
// "pty": it reads output from it into the tab's ring, writes input to it,
// and hands it to a window like any pty (THP §2.3) -- so rings, checkpoints,
// skip-ahead, handoff and in-place upgrades need no relay case at all. The
// relay holds the other end: dev's output goes in, keys come out as `in`.
//
// Hop by hop (THP §11): this keeper keeps each relayed tab's screen like its
// own, and resumes dev by dev's offsets (`attach.have`). A hand restart needs
// no network; a dropped network costs no redraw here; when dev skips ahead
// (a slow link) its snapshot arrives as output: reset, then the `vt` bytes.
//
// One link is one stream: a tab that floods beside another goes by a second
// link to its place (the command run once more), so a packet lost under the
// flood does not hold the other tab's bytes too. dev's keeper needs to know
// nothing of it: it gives a tab to the link that asked for it last.
//
// The link drops: tabs stay, keys are dropped (a late `rm` is worse than a
// lost one), and the relay retries with backoff (0.25 s, then 1 s .. 30 s) once a link
// that WAS up drops. One that never came up (a wrong password, no hand on
// dev) is `failed` until reached again. ssh asks its questions through
// askpass -- `hand` itself, as SSH_ASKPASS -- which asks the keeper, which
// asks the windows (keep_wire.hpp: ask / prompt / answer).
//
// POSIX only for now (a socket pair per tab, fork+exec of the command).

#include <hand/core/ipc.hpp>
#include <hand/core/keep_wire.hpp>

#include <toe/thp/thp.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace hand::keep {

class Relay {
  public:
    using Clock = std::chrono::steady_clock;
    using TabId = toe::thp::TabId;

    /// What the relay needs from its keeper.
    struct Host {
        virtual ~Host() = default;
        /// A tab of `place` appeared upstream: make it a tab of this keeper,
        /// with the socket `fd` as its pty (now the keeper's to close).
        /// TabId::none: it could not (the fd is closed either way).
        virtual TabId relay_add(const std::string& place, const toe::thp::TabInfo& info, int fd) = 0;
        /// Its title, cwd, program or size changed upstream.
        virtual void relay_meta(TabId tab, const toe::thp::TabInfo& info) = 0;
        /// Its program ended upstream; the last output is in the socket
        /// and the relay's end is closed (EOF follows the last byte).
        virtual void relay_ended(TabId tab, std::int32_t code) = 0;
        /// The answer to an `open` at a place (THP open.place).
        virtual void relay_opened(std::uint64_t link, std::uint32_t req, TabId tab, const std::string& error) = 0;
        /// A place changed (its state, its tabs): tell the windows.
        virtual void relay_changed() = 0;
        /// How its tty treats keys changed upstream (THP `mode`).
        virtual void relay_mode(TabId tab, std::uint8_t flags) = 0;
        virtual void relay_note(const std::string& line) = 0;
        /// A place's answer to a peek (or why there is none), for `link`.
        virtual void relay_peeked(std::uint64_t link, const ext::Peeked& p) = 0;
        /// Is ssh asking the user something on `place`'s behalf now (a password,
        /// a new host key)? Its hello is waited for as long as it is.
        [[nodiscard]] virtual bool relay_asking(const std::string& place) const = 0;
        /// This keeper's THP `instance`: a place that answers with it is this computer.
        [[nodiscard]] virtual const std::string& relay_instance() const = 0;
    };

    /// `address`: this keeper's (askpass finds it there); `exe`: hand itself.
    Relay(Host& host, std::string address, std::string exe);
    ~Relay();
    Relay(const Relay&) = delete;
    Relay& operator=(const Relay&) = delete;

    /// A second link to a place while one of its tabs floods beside another
    /// (on, unless told otherwise): one link is one stream, and a packet lost
    /// in it holds every tab's bytes behind it. The place's command is run once
    /// more, asking nobody anything; the tab that floods goes by that link and
    /// comes back when it has gone quiet.
    void second(bool on);

    /// Reach `name` by running `argv` -- or, already known, retry it now
    /// (argv empty: with the recipe it has). False with `why`.
    bool reach(const std::string& name, std::vector<std::string> argv, std::string* why = nullptr);
    /// Drop the link to `name` and forget it. Its tabs end HERE (the
    /// programs live on at the place).
    void leave(const std::string& name);
    /// THP open with open.place set: open it there; relay_opened answers.
    void open(std::uint64_t link, const toe::thp::Open& o);

    [[nodiscard]] bool owns(TabId tab) const;
    /// A window here shows it: show it on our link to its place too -- taken
    /// from another machine's window there, if one had it.
    void want(TabId tab);
    /// What a window here read as its title: its place's keeper lists it by
    /// that name too (if it takes one, ext::kTitleCap).
    void name(TabId tab, const std::string& title);
    /// A look at a tab there (ext peek): asked of its place, answered through
    /// Host::relay_peeked -- at once when it cannot be asked.
    void peek(std::uint64_t link, std::uint32_t req, TabId tab, std::uint64_t have, bool wait = false);
    /// Another machine's window shows it at its place now: listed here as
    /// shown, so a window here does not take it unasked.
    [[nodiscard]] bool elsewhere(TabId tab) const;
    void resize(TabId tab, std::uint16_t cols, std::uint16_t rows, std::uint16_t px_w, std::uint16_t px_h);
    /// The user closed it: end the program at its place.
    void end(TabId tab);
    /// The keeper let the tab go (ended, nobody shows it): close our end.
    void forget(TabId tab);

    [[nodiscard]] std::vector<ext::PlaceInfo> places() const;
    [[nodiscard]] std::size_t live() const;   ///< places with a link up or trying
    /// The run of `name`'s command now: `id` counts its starts (0: none yet),
    /// `live` while that command's link is open, `up` once it spoke THP.
    struct Run {
        std::uint64_t id = 0;
        bool live = false, up = false;
    };
    [[nodiscard]] Run run(const std::string& name) const;

    // ── the keeper's loop ──────────────────────────────────────────────────
    /// What to wait on; `tags` names each entry for ready().
    void waits(std::vector<ipc::Wait>& ws, std::vector<std::uint64_t>& tags);
    void ready(std::uint64_t tag);
    /// The earliest time tick() has something to do (or `d`).
    [[nodiscard]] Clock::time_point due(Clock::time_point d) const;
    void tick(Clock::time_point now);

    // ── an in-place upgrade (keep.cpp) ─────────────────────────────────────
    /// Everything, as bytes; `carry` gets every descriptor that must
    /// survive the exec.
    [[nodiscard]] std::string save(std::vector<std::intptr_t>& carry) const;
    /// The relay of a saved image (after Host's tabs are back).
    bool restore(std::string_view blob, std::string* why);
    /// Could a relay be restored from `blob`? (the dry run: reads only)
    [[nodiscard]] static bool verify(std::string_view blob, std::string* why);

    // ── a restart (THP §11: a relay that restarts) ─────────────────────────
    /// For disk: the places that were up, how they are reached, and the tabs
    /// a window here had there. No descriptors: nothing outlives a reboot.
    [[nodiscard]] std::string save_cold() const;
    /// Where the place's stream stands for a tab, less `unread` bytes the
    /// keeper has not read off its socket yet: what its screen here covers.
    [[nodiscard]] std::uint64_t upstream_at(TabId tab, std::size_t unread) const;
    /// Worth keeping on disk: a window here had it, and it has not ended.
    [[nodiscard]] bool keeps(TabId tab) const;
    /// A kept tab, back: its socket's relay end, and the place's offset its
    /// screen covers.
    struct Cold {
        int fd = -1;
        std::uint64_t upstream = 0;
    };
    /// After a restart: the places from save_cold, reached again at once,
    /// their tabs resumed by offset. The ids of the tabs it took (their fds
    /// are its own now; the caller closes the rest).
    std::vector<std::uint64_t> restore_cold(std::string_view blob, const std::map<std::uint64_t, Cold>& tabs);

    struct Impl;
  private:
    std::unique_ptr<Impl> p_;
};

/// `hand keep --stdio`: this process's stdin/stdout become a link to this
/// user's keeper (started if need be) -- what `ssh dev hand keep --stdio`
/// runs. Returns when either side closes; the exit code.
int bridge(const std::string& address);

}  // namespace hand::keep

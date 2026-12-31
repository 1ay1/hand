#pragma once
// hand::keep — the keeper: a THP host (toe's docs/THP.md; the protocol is
// toe::thp, pure and shared -- this is the part with ptys and sockets).
//
// `hand keep` runs one. It owns every tab's pty, so a tab outlives its
// window: closing hand, a crash or an update detaches, never ends. One
// thread, one loop, no locks: wait on the listener, the links and the ptys,
// then serve what is ready (step()).
//
// What it keeps per tab (docs/design/persistent-tabs.md §4):
//   ring        the newest output, [base, end), offsets counted from the tab's start
//   checkpoint  the screen at offset `at` -- sent by a window (which parsed it
//               anyway), or this keeper's own toe model, made only when output
//               nobody covered must leave the ring (no window watching)
// so attach is "resume from `have`" when the ring still holds it, else
// "snapshot + the ring after it" -- exact either way, and a byte is parsed
// twice only for tabs nobody is watching.
//
// Robustness (docs/design/persistent-tabs.md §10) -- the keeper holds every
// tab, so nothing a peer sends, and nothing a program does, may take it down
// or stall the others:
//   * a link is served in isolation: a throw, a garbled stream, a silent
//     peer (no hello in 5 s) or one that stops reading (64 MiB queued)
//     closes THAT link; its tabs detach, nothing ends
//   * every size and count from a peer is clamped (grid, layouts, links, tabs)
//   * input to a program that is not reading waits in a queue, never in a
//     blocking write; output a link is too slow for skips ahead with a fresh
//     snapshot (THP §7) instead of stalling the program
//   * an ended tab's program gets SIGHUP, then SIGKILL after 3 s, and is
//     reaped without the loop ever sleeping: no zombies, no stalls
//   * shared memory is never trusted for a bound (core/ring.hpp)
//
// In-place upgrade (POSIX): the keeper becomes a new binary in the SAME
// process -- pid, ptys, rings, sockets, handed-off tabs and half-arrived
// frames all carry over through exec, so windows never notice. A dry run of
// the new binary must read the state first; if it cannot, nothing changes.
// Triggered by `hand keep --upgrade` (SIGUSR2), or by the keeper itself
// when the binary it runs is replaced on disk (a rebuild, a package update).

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hand::keep {

struct Options {
    std::string address;               ///< "" = this user's (ipc::keep_address)
    std::string place;                 ///< what it calls itself; "": its computer's name
    std::size_t ring = 8u << 20;       ///< output kept per tab before it must be covered
    int linger_ms = 10000;             ///< exit this long after the last tab and link are gone (<0: never)
    std::string who = "hand";
    /// POSIX: become the binary at `exe` when it changes on disk (and has
    /// sat still for a few seconds). Off for keepers that live inside
    /// another program (the self-test): exec would replace that program.
    bool auto_upgrade = false;
    std::string exe;                   ///< what to upgrade to; "" = this binary
    std::string log;                   ///< append a line per event here ("" = nowhere)
    /// THP §6.1: keep every live tab here (its screen, folder, size; the
    /// layouts; the places) so a restart -- a reboot -- brings them back.
    /// "" = not kept (keepers inside another program); `hand keep` sets it
    /// (keep_disk.hpp folder_for), HAND_KEEP_DISK=0 turns it off.
    std::string disk;
    /// A command that ends in a tab no window shows (put away, or left
    /// running when the window closed) is told on the desktop (keep_watch.hpp).
    /// Off for keepers inside another program; `hand keep` turns it on
    /// (HAND_KEEP_NOTIFY=0: off). `tell`, if set, is told instead (tests).
    bool notify = false;
    std::function<void(const std::string& title, const std::string& body)> tell;
    /// A password or a key's passphrase ssh asked for, once it let ssh in, is
    /// given again when that place's link is made again -- for this keeper's
    /// life, in its memory: never on disk, never across an upgrade.
    /// HAND_KEEP_REMEMBER=0: every one is asked for every time.
    bool remember = true;
    /// A place gets a second link while one of its tabs floods beside
    /// another (keep_relay.hpp). HAND_KEEP_SECOND=0: one link a place, always.
    bool second = true;
    /// This process is the keeper and nothing else (`hand keep`): it writes
    /// its tabs to disk in a child of its own (POSIX: a fork), so the thread
    /// that serves every link does not wait for a disk. A keeper inside
    /// another program (the self-test's) writes them itself.
    bool alone = false;
};

class Keeper {
  public:
    explicit Keeper(Options o);
    ~Keeper();
    Keeper(const Keeper&) = delete;
    Keeper& operator=(const Keeper&) = delete;

    /// Listening (false: another keeper serves this address).
    [[nodiscard]] bool ok() const noexcept;
    /// One turn: wait up to timeout_ms for something, serve it. False once
    /// the keeper has lingered idle past linger_ms (time to exit).
    bool step(int timeout_ms);
    /// step() until it says stop. The process exit code.
    int run();

    [[nodiscard]] std::size_t tabs() const noexcept;
    [[nodiscard]] std::size_t links() const noexcept;

    /// POSIX: become Options::exe in this process, every tab and link with
    /// it. Returns only when it did not happen (`why` says why); this image
    /// then carries on as if never asked.
    bool upgrade(std::string* why = nullptr);

    /// A keeper resumed from an upgrade's state (`hand keep --resume FD`).
    [[nodiscard]] static std::unique_ptr<Keeper> resume(int fd, std::string* why);
    /// Can this binary resume that state? (`hand keep --verify-state FD`,
    /// the old image's dry run; reads only, starts nothing.)
    [[nodiscard]] static bool verify(int fd, std::string* why);

    struct Impl;
  private:
    explicit Keeper(std::unique_ptr<Impl> p);
    std::unique_ptr<Impl> p_;
};

/// What a running keeper says about itself (its hello and tab list).
struct Status {
    std::uint32_t pid = 0;
    std::uint64_t generation = 1;      ///< 1 + upgrades in place so far
    std::uint64_t since = 0;           ///< unix seconds the first image started
    std::string who;                   ///< "hand 0.5.0": the binary serving now
    std::string refused;               ///< the last upgrade it refused, and why
    bool can_upgrade = false;          ///< it upgrades in place (`x-hand-upgrade`); older keepers do not
    bool does_places = false;          ///< it reaches other machines (x-hand-place); older keepers do not
    struct Tab {
        std::uint64_t id = 0;
        std::string title, cwd, program;
        std::uint16_t cols = 0, rows = 0;
        std::uint8_t state = 0;        ///< THP TabInfo::State: 0 free, 1 shown, 2 ended
        std::string place;             ///< "": here; else where it runs (relayed)
    };
    std::vector<Tab> tabs;
    struct Place {
        std::string name, detail, who;
        std::uint8_t state = 0;        ///< keep_wire.hpp PlaceInfo::State: 0 connecting, 1 up, 2 retrying, 3 failed
        std::uint32_t tabs = 0;
        std::string same;              ///< PlaceInfo::same: the place that is this very machine and speaks for it
    };
    std::vector<Place> places;
};
[[nodiscard]] std::optional<Status> status(const std::string& address = {}, int timeout_ms = 2000);

/// Ask the keeper at `address` to reach place `name` by running `argv`
/// (empty: an ssh to `name`, keep_relay.hpp ssh_recipe), answering ssh's
/// questions on this process's terminal; wait until it is up or failed.
/// The exit code for `hand keep --reach`.
int reach(const std::string& address, const std::string& name, std::vector<std::string> argv);
/// Drop the link to place `name` (its tabs live on there).
int leave(const std::string& address, const std::string& name);
/// `hand keep --open [-- command...]`: a tab running `argv` (empty: the
/// shell), kept with no window showing it until one opens it.
int open(const std::string& address, std::vector<std::string> argv);

/// Ask the keeper at `address` to upgrade in place, and wait (up to
/// timeout_ms) until it answers as the next generation. False with `why`.
bool request_upgrade(const std::string& address, std::string* why, int timeout_ms = 15000);

/// `hand keep [--address A] [--linger MS]`: be the keeper; `--status`,
/// `--upgrade`: ask the running one; `--stdio`: be a link to it on stdin and
/// stdout (what ssh runs); `--reach NAME [-- CMD...]`, `--leave NAME`:
/// places. The exit code. `version`: hand's.
int main(int argc, char** argv, std::string_view version = {});

/// A keeper is listening at `address` ("" = this user's), or one is started
/// (detached, outliving this process) and waited for. False: none could be.
[[nodiscard]] bool ensure(const std::string& address = {});

/// Is this process ssh's SSH_ASKPASS, run by a keeper reaching a place
/// (HAND_ASKPASS is set)? main() asks before anything else.
[[nodiscard]] bool is_askpass();
/// Be it: ask the keeper (which asks a window), print the answer. The exit
/// code ssh reads (0: answered).
int askpass(int argc, char** argv);

/// The command that reaches `dest` over ssh: `ssh <opts> -T <dest> -- hand keep --stdio`,
/// with what keeps a link honest (keepalives) and nothing that forwards.
[[nodiscard]] std::vector<std::string> ssh_recipe(const std::string& dest, const std::vector<std::string>& ssh_opts = {});

}  // namespace hand::keep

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

#include <cstdint>
#include <memory>
#include <string>

namespace hand::keep {

struct Options {
    std::string address;               ///< "" = this user's (ipc::keep_address)
    std::string place = "this computer";
    std::size_t ring = 8u << 20;       ///< output kept per tab before it must be covered
    int linger_ms = 10000;             ///< exit this long after the last tab and link are gone (<0: never)
    std::string who = "hand";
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

    struct Impl;
  private:
    std::unique_ptr<Impl> p_;
};

/// `hand keep [--address A] [--linger MS]`: be the keeper. The exit code.
int main(int argc, char** argv);

/// A keeper is listening at `address` ("" = this user's), or one is started
/// (detached, outliving this process) and waited for. False: none could be.
[[nodiscard]] bool ensure(const std::string& address = {});

}  // namespace hand::keep

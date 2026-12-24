#pragma once
// hand::OutputCredit — one shell's flow control, shared by its reader thread
// and the UI.
//
//   reader thread                         UI (the jaal loop)
//   ─────────────                         ──────────────────
//   free()? ── spend() ── send Output{chunk, credit} ──▶ feed it to toe
//   wait(pty) ◀──────────── wakes ◀──────────────────── give_back()
//
// At most ONE chunk is with the UI at a time, so a firehose (`yes`) is
// throttled by the kernel's pty buffer instead of flooding the mailbox. The
// credit travels INSIDE the Output it pays for, so the UI never looks
// anything up and a closed tab cannot strand it: whatever the UI does with
// the chunk, the message comes back with the credit attached.
//
// Threads share one OutputCredit through mayag::CoOwned, which requires
// mayag::Sync -- PROVEN below by jaal, from the two fields: a Waker (const
// ends) and a mayag::Flag.

#include <hand/core/platform.hpp>

#include <mayag/core/sync.hpp>

#include <cstdint>

namespace hand {

class OutputCredit {
  public:
    OutputCredit() = default;
    OutputCredit(const OutputCredit&) = delete;
    OutputCredit& operator=(const OutputCredit&) = delete;

    /// Reader: may a chunk go out now (none is with the UI)?
    [[nodiscard]] bool free() const noexcept { return !out.up(); }
    /// Reader: a chunk is on its way.
    void spend() noexcept { out.raise(); }
    /// Reader: the loop is gone, so the chunk never left.
    void refund() noexcept { out.lower(); }
    /// UI: the chunk is fed; the reader may send the next one. It is woken
    /// only if it said it waits for that (wanting()): a reader with nothing
    /// to send sleeps on its pty, and a spinner's sixty chunks a second were
    /// sixty wakes to tell it so.
    void give_back() noexcept {
        (void)out.take();   // (an exchange, as wanting()'s is: of the two that cross, one sees the other)
        if (wants.up()) wake.signal();
    }
    /// Reader: it has bytes to send and waits for the credit (true), or has
    /// it or needs none (false). After wanting(true) the reader looks at
    /// free() once more before it sleeps: a give_back() between the two is
    /// then seen by one side or the other.
    void wanting(bool on) noexcept { if (on) (void)wants.raise_first(); else wants.lower(); }
    /// Reader: sleep until the pty has bytes, the credit comes back, someone
    /// nudges, or the timeout passes (< 0: none). pty = -1 watches only the
    /// credit (back-pressured).
    [[nodiscard]] plat::Ready wait(std::intptr_t pty, int timeout_ms) const {
        return plat::wait_readable(wake, pty, timeout_ms);
    }
    /// Reader: consume the wakeups that were collected.
    void settle() const noexcept { wake.drain(); }
    /// Any thread: end the reader's sleep (it is asked to stop).
    void nudge() const noexcept { wake.signal(); }

    // Public on purpose: the state jaal checks.
    const plat::Waker wake;
    mayag::Flag out;   ///< a chunk is with the UI
    mayag::Flag wants; ///< the reader sleeps until the credit is back
};
static_assert(mayag::Sync<OutputCredit>, "OutputCredit must be safe to share between a reader and the UI");

}  // namespace hand

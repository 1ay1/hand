// hand::fx — the pty reader: one background stream per shell (see fx.hpp).

#include "fx.hpp"

#include <hand/core/credit.hpp>
#include <hand/core/output_slice.hpp>
#include <hand/core/platform.hpp>

#include <algorithm>
#include <chrono>
#include <mayag/core/sync.hpp>

namespace hand::fx {

void read_pty(Sink out, std::stop_token st, mayag::CoOwned<Pty> pty, SessionId sid) {
    // This reader co-owns the pty: the fd stays open until it returns, even
    // if the tab is closed under it (the stream is then stopped, and the
    // last owner out closes the fd).
    const int fd = pty->fd();
    // Pipelined: while one chunk is with the UI the reader keeps draining the
    // pty into the next, so the producer never stalls on the (tiny, ~1 KB on
    // macOS) pty buffer; only when that next chunk is full (kCap) does it
    // stop reading -- and then the producer blocks, which is the throttle.
    constexpr std::size_t kCap = 4u << 20;
    // Each Output costs at most ~4 ms of parsing (core/output_slice.hpp): a
    // bigger one holds the frame and the next key behind it, and while that
    // frame is late the reader piles up an even bigger next one -- a
    // feedback loop that once ran a `yes` flood down to 8 fps.
    auto credit = mayag::CoOwned<OutputCredit>::make();   // this reader's, shared with the UI through each Output
    // What was read and not yet shipped is buf[head, end): a slice moves
    // `head`, and the shipped prefix is dropped only when it is most of the
    // buffer -- not erased off the front of up to 4 MB after every slice.
    std::string buf;
    std::size_t head = 0;
    // a keeper's tab (core/pty.hpp is_kept): what it held that this window
    // has not shown comes first, and every byte read goes to the shared ring
    buf = pty->prelude();
    const bool kept = pty->is_kept();
    const auto pending = [&] { return buf.size() - head; };
    bool alive = true;
    const auto ship = [&] {
        // a slice is bounded by its parse cost, not its size (output_slice.hpp)
        const std::string_view rest = std::string_view{buf}.substr(head);
        const std::size_t n = output_slice(rest);
        std::string chunk;
        if (head == 0 && n >= buf.size()) chunk = std::exchange(buf, std::string{});
        else {
            chunk.assign(rest.substr(0, n));
            head += n;
            if (head >= buf.size()) { buf.clear(); head = 0; }
        }
        credit->spend();
        if (!out.send(App::Output{std::move(chunk), sid, credit, pending() > 0})) credit->refund();
    };
    const auto compact = [&] {   // before reading more: the shipped prefix goes
        if (head > 0 && head * 2 >= buf.size()) { buf.erase(0, head); head = 0; }
    };
    // Streaming (a slice went out under a millisecond ago): gather, don't
    // ship every few hundred bytes the pty hands over. Each Output is two
    // thread wakes (to the UI and the credit back); shipped a read at a time
    // a flood cost ~66k context switches a second, two cores ping-ponging
    // for what one slice does. A lone echo after a quiet spell still goes at
    // once; a stream waits at most kGather for kBatch to pile up.
    using clock = std::chrono::steady_clock;
    constexpr std::chrono::microseconds kGather{1000};
    constexpr std::size_t kBatch = 64u << 10;
    clock::time_point last_ship{}, gather_since{};
    const auto gathering = [&](clock::time_point now) {
        if (pending() >= kBatch || !alive) return false;
        if (now - last_ship > kGather) return false;   // quiet before: this is an echo, not a stream
        if (gather_since == clock::time_point{}) gather_since = now;
        return now - gather_since < kGather;
    };
    LineFeeds lines{fd};   // (core/pty.hpp: LF -> CR LF taken over from the kernel during a flood)
    bool held = false;     // stopped at kCap (and the kernel's ONLCR handed back for it)
    // A quiet pty is slept on until it has something to say: a stop wakes the
    // reader itself, so there is nothing to look up 20 times a second, in
    // every tab, all day. Not a ConPTY's: only asking tells that its child
    // is gone (below).
    const std::stop_callback on_stop{st, [&credit] { credit->nudge(); }};
    constexpr int kQuiet = MAYAG_OS_WINDOWS ? 50 : -1;
    bool quiet = false;    // a whole wait passed with nothing read, and the flood's end was seen to
    while (!st.stop_requested()) {
        const bool busy = !credit->free();
        if (!busy && pending() > 0) {
            const auto now = clock::now();
            if (!gathering(now)) {
                ship();
                last_ship = now;
                gather_since = {};
                continue;
            }
        }
        if (!alive) {
            if (busy) {   // the last output lands before the exit
                credit->wanting(true);
                if (!credit->free()) {
                    (void)credit->wait(-1, 50);
                    credit->settle();
                }
                credit->wanting(false);
                continue;
            }
            int code = -1;
            // bounded: ~200 ms, and on a kept tab ~1.5 s: the keeper reaped it,
            // and an older one looks only once a second
            for (int i = 0; i < (kept ? 150 : 20) && code < 0 && !st.stop_requested(); ++i) {
                code = pty->reap();
                if (code < 0) mayag::pause_for(std::chrono::milliseconds(10));
            }
            out.send(App::Exited{std::max(code, 0), sid});
            return;
        }
        const bool room = pending() < kCap;
        // At the cap the reader stops reading: what the kernel holds must
        // not wait there untranslated across a mode change (LineFeeds).
        if (!room && !held) {
            held = true;
            const std::size_t was = buf.size();
            alive = lines.rest(buf);
            if (kept) pty->tee(std::string_view{buf}.substr(was));
            continue;
        }
        if (room) held = false;
        // pty = -1 while back-pressured, so a stalled reader waits only on
        // the credit, never on the pty.
        // gathering: back within the gather window to ship what came
        const bool gather = gather_since != clock::time_point{};
        // The credit's return is asked for only with bytes to send for it:
        // a reader that holds none sleeps on its pty, and is not woken to
        // be told that a chunk nothing follows was fed (a spinner: sixty
        // wakes a second, each a write by the UI and a read here).
        const bool owed = busy && pending() > 0;
        if (owed) {
            credit->wanting(true);
            if (credit->free()) {   // given back meanwhile
                credit->wanting(false);
                continue;
            }
        }
        // (never without an end while the credit is owed: were its return ever missed, 50 ms is the worst of it)
        const plat::Ready r = credit->wait(room ? pty_handle(fd) : -1, gather ? 1 : quiet && room && !owed ? kQuiet : 50);
        if (owed) credit->wanting(false);
        quiet = false;
        if (r.error) { alive = false; continue; }
        if (r.woke) credit->settle();
        (void)pty->flush();   // (what is left goes by itself, fx::pty_write: a quiet reader sleeps)
        if (room && r.data) {
            compact();
            const std::size_t was = buf.size();
            alive = lines.read(buf);
            if (kept) pty->tee(std::string_view{buf}.substr(was));
        }
        // A quiet pty: ask whether the child is gone. On POSIX a dead child
        // breaks the pty (r.data, then EOF above); a ConPTY pipe stays open
        // until the pseudoconsole is closed, so only pty_read can tell, and
        // without this `exit` left the tab (and the window) open forever.
        // Quiet for the whole wait: a flood is over (LineFeeds::rest).
        else if (room && !r.woke) {
            compact();
            const std::size_t was = buf.size();
            alive = gather ? lines.read(buf) : lines.rest(buf);
            if (kept) pty->tee(std::string_view{buf}.substr(was));
            quiet = !gather && buf.size() == was;
        }
    }
}

}  // namespace hand::fx

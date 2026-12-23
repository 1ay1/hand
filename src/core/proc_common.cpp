// hand::proc — what every OS does the same way (one implementation).

#include <hand/core/proc.hpp>

#include <mayag/core/sync.hpp>

#include <chrono>
#include <string>
#include <unordered_map>
#include <vector>

// It owns its pipes, its child and its buffers: whoever holds the unique_ptr
// is its only user.
MAYAG_SENDABLE(hand::proc::Channel);

namespace hand::proc {

namespace {
using Channels = std::vector<std::unique_ptr<Channel>>;
using Idle     = std::unordered_map<std::string, Channels>;
// The pool's state, locked only to move unique_ptrs in and out of a map.
// Closing a channel kills and reaps its child, so what leaves the map is
// returned and closed after the lock is let go.
mayag::Cell<Idle>& pool_state() {
    static mayag::Cell<Idle> s;   // lives until exit: its channels' children are ended then
    return s;
}
/// Pull every channel idle longer than `max_idle` out of `idle` into `out`.
void sweep(Idle& idle, std::chrono::seconds max_idle, Channels& out) {
    const auto now = std::chrono::steady_clock::now();
    for (auto& [k, v] : idle)
        for (auto it = v.begin(); it != v.end();)
            if (now - (*it)->used > max_idle) { out.push_back(std::move(*it)); it = v.erase(it); }
            else ++it;
}
}  // namespace

ChannelPool& channels() {
    static ChannelPool p;
    return p;
}

std::unique_ptr<Channel> ChannelPool::take(const std::string& key, std::chrono::seconds max_idle) {
    auto [got, stale] = pool_state().with([](Idle& idle, std::string k, std::chrono::seconds age) {
        std::pair<std::unique_ptr<Channel>, Channels> r;
        sweep(idle, age, r.second);
        if (auto it = idle.find(k); it != idle.end() && !it->second.empty()) {
            r.first = std::move(it->second.back());   // the most recently used: the warmest
            it->second.pop_back();
        }
        return r;
    }, key, max_idle);
    return std::move(got);   // `stale` closes here, outside the lock
}

void ChannelPool::give(const std::string& key, std::unique_ptr<Channel> ch, std::size_t keep) {
    if (!ch || ch->broken()) return;
    ch->used = std::chrono::steady_clock::now();
    const auto extra = pool_state().with([](Idle& idle, std::string k, std::unique_ptr<Channel> c, std::size_t most) {
        auto& v = idle[k];
        if (v.size() < most) v.push_back(std::move(c));
        return c;   // (null once pushed)
    }, key, std::move(ch), keep);
}

void ChannelPool::drop(const std::string& prefix) {
    const auto gone = pool_state().with([](Idle& idle, std::string p) {
        Channels out;
        for (auto& [k, v] : idle)
            if (k.starts_with(p)) {
                for (auto& c : v) out.push_back(std::move(c));
                v.clear();
            }
        return out;
    }, prefix);
}

std::size_t ChannelPool::idle(const std::string& key) {
    return pool_state().read([](const Idle& idle, const std::string& k) {
        const auto it = idle.find(k);
        return it == idle.end() ? std::size_t{0} : it->second.size();
    }, key);
}

}  // namespace hand::proc

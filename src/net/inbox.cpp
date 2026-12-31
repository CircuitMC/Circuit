// SPDX-License-Identifier: AGPL-3.0-only
#include "inbox.hpp"
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>

namespace circuit::net {

BoundedInbox::BoundedInbox(InboxLimits limits) : limits_(limits) {
    const auto max = std::numeric_limits<std::size_t>::max();
    if (!limits.sessions || !limits.packets || !limits.bytes ||
        limits.packets > max - 2 || limits.sessions > batch_.events.max_size() / (limits.packets + 2) ||
        limits.sessions > max / limits.bytes)
        throw std::invalid_argument("invalid inbox limits");
}

void BoundedInbox::publish(ConnId from, decltype(InboundEvent::payload) payload) {
    // Advance only after successful insertion, under the same lock as take.
    batch_.events.push_back({batch_.cutoff + 1, from, std::move(payload)});
    ++batch_.cutoff;
    if (batch_.events.size() == 1) available_.notify_one();
}

BoundedInbox::Admission BoundedInbox::try_admit(JoinRequest request) {
    if (!request.peer || request.peer->closed()) return Admission::stale;
    const auto id = request.peer->id();
    std::lock_guard lock(mutex_);
    // A retired generation can still be in the current batch when its
    // successor joins. Two live generations of one slot cannot coexist.
    auto next = sessions_.upper_bound({id.reactor, id.slot, std::numeric_limits<std::uint32_t>::max()});
    if (next != sessions_.begin()) {
        const auto& [last, usage] = *std::prev(next);
        if (last.reactor == id.reactor && last.slot == id.slot && (!usage.left || last.generation >= id.generation))
            return Admission::stale;
    }
    if (sessions_.size() == limits_.sessions) return Admission::full;
    auto session = sessions_.emplace_hint(next, id, Usage{});
    try {
        publish(id, std::move(request));
    } catch (...) {
        sessions_.erase(session);
        throw;
    }
    return Admission::accepted;
}

void BoundedInbox::admit(JoinRequest request) {
    if (try_admit(std::move(request)) == Admission::full)
        throw std::length_error("inbox session quota exceeded");
}

std::optional<BoundedInbox::Room> BoundedInbox::room_for(ConnId id, std::size_t bytes) {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(id);
    if (it == sessions_.end() || it->second.left) return {};
    const auto& used = it->second;
    if (used.packets < limits_.packets && bytes <= limits_.bytes - used.bytes)
        return Room{limits_.packets - used.packets, limits_.bytes - used.bytes, {}};

    // All blocked producers share the next drain notification. The token
    // remains signalled even if a take wins the race with registration.
    if (!drained_) drained_.emplace();
    return Room{limits_.packets, limits_.bytes, drained_->token()};
}

void BoundedInbox::receive(ConnId from, Bytes packet) {
    std::lock_guard lock(mutex_);
    auto it = sessions_.find(from);
    if (it == sessions_.end() || it->second.left) return;
    auto& used = it->second;
    const auto size = packet.size();
    if (used.packets == limits_.packets || size > limits_.bytes - used.bytes)
        throw std::length_error("inbox packet quota exceeded");
    // Discard excess sender-owned capacity to keep retained payload
    // allocations within the byte quota.
    if (packet.capacity() > size) packet = Bytes(packet);
    publish(from, std::move(packet));
    ++used.packets;
    used.bytes += size;
}

void BoundedInbox::leave(ConnId from) {
    std::lock_guard lock(mutex_);
    auto it = sessions_.find(from);
    if (it == sessions_.end() || it->second.left) return;
    publish(from, Leave{});
    it->second.left = true;
}

InboundBatch BoundedInbox::take_batch() {
    InboundBatch result;
    std::optional<pace::cancellation_source> wake;
    {
        std::lock_guard lock(mutex_);
        result.cutoff = batch_.cutoff;
        if (batch_.events.empty()) return result;
        result.events.swap(batch_.events);
        for (auto it = sessions_.begin(); it != sessions_.end();) {
            if (it->second.left) it = sessions_.erase(it);
            else {
                it->second = {};
                ++it;
            }
        }
        wake = std::exchange(drained_, std::nullopt);
    }
    // Cancellation is thread-safe. Do not call into a reactor while locked.
    if (wake) wake->request_cancellation();
    return result;
}

bool BoundedInbox::wait_until(std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    return available_.wait_until(lock, deadline, [&] { return !batch_.events.empty(); });
}

std::size_t BoundedInbox::pending() const {
    std::lock_guard lock(mutex_);
    return batch_.events.size();
}

} // namespace circuit::net

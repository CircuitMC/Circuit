// SPDX-License-Identifier: AGPL-3.0-only
#include "outbox.hpp"
#include "listener.hpp"
#include <circuit/protocol/framing.hpp>
#include <stdexcept>
#include <utility>

namespace circuit::net {
namespace {
// Also bound metadata for many tiny frames, including overflow markers.
constexpr std::size_t max_queued_items = 16384;
constexpr std::size_t max_staged_items = 65536;

// An externally supplied frame can retain unused capacity beyond its
// wire-byte charge. Compact once before handing it to many recipients.
Frame compact(const Frame& frame) {
    return frame->capacity() > frame->size() ? std::make_shared<const Bytes>(*frame) : frame;
}

// Stands for a packet that no frame can hold. Its recipients would lose
// their view of the world without it, so sending it closes them.
const Frame& undeliverable() {
    static const Frame frame = std::make_shared<const Bytes>();
    return frame;
}
} // namespace

Output::Output(pace::io_context& io, std::int32_t protocol, const ListenerConfig& config)
    : io_(io), wire_(protocol), threshold_(config.compression_threshold),
      max_queued_(config.max_queued_bytes), max_staged_(config.max_staged_bytes), timeout_(config.write_timeout) {}

class Output::Producer final : public Outbox {
public:
    explicit Producer(std::shared_ptr<Output> output) : output_(std::move(output)) {}

    Frame share(std::span<const std::byte> packet) override {
        if (packet.empty()) throw std::invalid_argument("empty play packet");
        auto frame = protocol::try_encode_frame(packet, output_->threshold_);
        return frame ? compact(std::make_shared<const Bytes>(std::move(*frame))) : undeliverable();
    }

    void send(ConnId to, std::span<const std::byte> packet) override {
        if (accepts(to)) send(to, share(packet));
    }

    void send(ConnId to, const Frame& frames) override {
        if (sendable(frames) && accepts(to)) stage(to, compact(frames), false);
    }

    void send(std::span<const ConnId> to, const Frame& frames) override {
        if (!sendable(frames)) return;
        const auto shared = compact(frames);
        for (const auto id : to) if (accepts(id)) stage(id, shared, false);
    }

    void kick(ConnId to, std::string_view reason) override {
        if (accepts(to)) stage(to, share(output_->wire_.play_disconnect(reason)), true);
    }

    void flush() override {
        auto& out = *output_;
        {
            std::lock_guard lock(out.mutex_);
            if (!out.stopped_) {
                for (auto& [id, pending] : staged_) {
                    auto it = out.queues_.find(id);
                    if (it == out.queues_.end() || it->second.terminal) continue;
                    out.enqueue(it->second, pending.frames, pending.bytes, pending.kick, pending.overflow);
                }
            }
        }
        staged_.clear();
        bytes_ = items_ = 0;
    }

private:
    struct Pending {
        std::vector<Frame> frames;
        std::size_t bytes{};
        bool kick{}, overflow{};
    };

    static bool sendable(const Frame& frame) {
        return frame && (!frame->empty() || frame == undeliverable());
    }

    bool active(ConnId id) const {
        auto it = output_->queues_.find(id);
        return !output_->stopped_ && it != output_->queues_.end() && !it->second.terminal;
    }

    bool accepts(ConnId id) const {
        if (auto it = staged_.find(id); it != staged_.end() && (it->second.kick || it->second.overflow)) return false;
        // A different producer may have flushed a kick since our last send.
        std::lock_guard lock(output_->mutex_);
        return active(id);
    }

    void stage(ConnId id, const Frame& frame, bool kick) {
        const auto size = frame->size();
        // A broadcast can fill the area shared by all recipients however
        // little each of them has queued. Hand it over early: this keeps the
        // order, and only a reader over its own limit is closed.
        if (items_ == max_staged_items || size > output_->max_staged_ - bytes_) {
            flush();
            if (!accepts(id)) return;
        }
        const auto it = staged_.find(id);
        const auto prior = it == staged_.end() ? 0 : it->second.bytes;
        const auto count = it == staged_.end() ? 0 : it->second.frames.size();
        const bool overflow = frame == undeliverable() || size > output_->max_staged_ ||
                              size > output_->max_queued_ - prior || count == max_queued_items;
        auto& pending = staged_[id];
        if (overflow) {
            // Remember a single close request until flush without retaining
            // any of the rejected connection's frames.
            pending = {};
            pending.overflow = true;
            bytes_ -= prior;
            items_ -= count;
        } else {
            pending.frames.push_back(frame);
            pending.kick = kick;
            pending.bytes += size;
            bytes_ += size;
        }
        ++items_;
    }

    std::shared_ptr<Output> output_;
    std::map<ConnId, Pending> staged_;
    std::size_t bytes_{}, items_{};
};

std::unique_ptr<Outbox> Output::producer(std::shared_ptr<Output> output) {
    return std::make_unique<Producer>(std::move(output));
}

void Output::attach(std::shared_ptr<ConnectionPeer> peer, std::function<void(bool)> start) {
    const auto id = peer->id();
    std::lock_guard lock(mutex_);
    queues_.emplace(id, Queue{std::move(peer), std::move(start), {}, false, false, {}});
}

void Output::detach(ConnId id) {
    std::lock_guard lock(mutex_);
    if (auto it = queues_.find(id); it != queues_.end()) {
        it->second.peer->queued_.store(0);
        queues_.erase(it);
    }
}

void Output::enqueue(Queue& q, std::span<const Frame> frames, std::size_t bytes, bool kick, bool overflow) {
    const auto queued = q.peer->queued_bytes();
    if (overflow || bytes > max_queued_ - queued || frames.size() > max_queued_items - q.frames.size()) {
        // Interrupt a blocked writer, even when the inbox is full.
        q.terminal = q.overflow = true;
        io_.post([start = q.start] { start(true); });
        return;
    }
    const bool idle = q.frames.empty();
    q.frames.insert(q.frames.end(), frames.begin(), frames.end());
    q.peer->queued_.store(queued + bytes);
    if (kick) {
        q.terminal = true;
        q.closing = pace::deadline::after(timeout_);
    }
    // In-flight frames remain at the front until complete().
    // The empty-to-nonempty transition owns the only wakeup.
    if (idle) io_.post([start = q.start] { start(false); });
}

void Output::disconnect(std::string_view reason) {
    const std::array frames{std::make_shared<const Bytes>(protocol::encode_frame(wire_.play_disconnect(reason), threshold_))};
    std::lock_guard lock(mutex_);
    if (stopped_) return;
    for (auto& [_, q] : queues_)
        if (!q.terminal) enqueue(q, frames, frames.front()->size(), true, false);
}

void Output::disconnect(ConnId id, std::string_view reason) {
    const std::array frames{std::make_shared<const Bytes>(protocol::encode_frame(wire_.play_disconnect(reason), threshold_))};
    std::lock_guard lock(mutex_);
    const auto it = queues_.find(id);
    if (!stopped_ && it != queues_.end() && !it->second.terminal) enqueue(it->second, frames, frames.front()->size(), true, false);
}

void Output::stop() {
    std::lock_guard lock(mutex_);
    stopped_ = true;
}

Output::Write Output::next(ConnId id) {
    std::lock_guard lock(mutex_);
    Write write;
    auto it = queues_.find(id);
    if (it == queues_.end() || it->second.overflow || stopped_) return write;
    const auto& q = it->second;
    // A large frame goes alone. Smaller immutable frames share a write.
    for (const auto& frame : q.frames) {
        if (write.count == write.frames.size() || (write.count && write.bytes + frame->size() > 65536)) break;
        write.frames[write.count++] = frame;
        write.bytes += frame->size();
    }
    write.last = q.terminal && write.count == q.frames.size();
    write.deadline = earlier(q.closing, pace::deadline::after(timeout_));
    return write;
}

bool Output::complete(ConnId id, const Write& write) {
    std::lock_guard lock(mutex_);
    auto it = queues_.find(id);
    if (it == queues_.end()) return false;
    auto& q = it->second;
    for (std::size_t i = 0; i < write.count; ++i) q.frames.pop_front();
    q.peer->queued_.fetch_sub(write.bytes);
    return !q.frames.empty();
}

} // namespace circuit::net

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/net/link.hpp>
#include <circuit/protocol/framing.hpp>
#include <pace/runtime/cancellation.hpp>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>

namespace circuit::net {

struct InboxLimits {
    // Includes closed generations until their leave has been consumed.
    std::size_t sessions{128};
    // Per generation, in addition to its join and leave. Bytes include
    // packet IDs and fields after decryption and decompression.
    std::size_t packets{64};
    std::size_t bytes{protocol::FrameLimits{}.max_uncompressed};
};

// One producer per ConnId. Producers close a peer before leave and assign
// strictly increasing generations on slot reuse. All producers publish to
// one stream. The consumer detaches a complete prefix across connections.
class BoundedInbox final : public PlayHost, public Inbox {
public:
    explicit BoundedInbox(InboxLimits limits = {});

    // Late or duplicate operations are ignored. Direct synchronous producers
    // get length_error on quota exhaustion. Listener handles a full inbox
    // before publishing, including when passed a PlayHost&.
    void admit(JoinRequest request) override;
    void receive(ConnId from, Bytes packet) override;
    void leave(ConnId from) override;
    [[nodiscard]] InboundBatch take_batch() override;
    [[nodiscard]] std::size_t pending() const;

    // Single consumer. True if input is pending when we finish checking,
    // even at the deadline. Does not reserve a prefix or release quota.
    [[nodiscard]] bool wait_until(std::chrono::steady_clock::time_point deadline);

private:
    friend class Listener;
    struct Usage {
        std::size_t packets{}, bytes{};
        bool left{};
    };
    enum class Admission { accepted, stale, full };
    [[nodiscard]] Admission try_admit(JoinRequest request);

    // The single producer can use this allowance until it runs out.
    // A concurrent take can only increase the actual available space.
    struct Room {
        std::size_t packets{}, bytes{};
        pace::cancellation_token drained;
    };
    // Nothing for a session that has left.
    [[nodiscard]] std::optional<Room> room_for(ConnId id, std::size_t bytes);
    void publish(ConnId from, decltype(InboundEvent::payload) payload);

    const InboxLimits limits_;
    mutable std::mutex mutex_;
    std::condition_variable available_;
    std::map<ConnId, Usage> sessions_;
    InboundBatch batch_;
    std::optional<pace::cancellation_source> drained_;
};

} // namespace circuit::net

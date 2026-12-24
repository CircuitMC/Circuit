// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <circuit/net/link.hpp>
#include <pace/runtime/io_context.hpp>
#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <mutex>

namespace circuit::net {

struct ListenerConfig;

class ConnectionPeer final : public Peer {
public:
    ConnectionPeer(ConnId id, std::int32_t protocol) : id_(id), protocol_(protocol) {}
    ConnId id() const override { return id_; }
    std::int32_t protocol() const override { return protocol_; }
    bool closed() const override { return closed_.load(); }
    std::size_t queued_bytes() const override { return queued_.load(); }
    void close() { closed_.store(true); }

private:
    friend class Output;
    ConnId id_;
    std::int32_t protocol_;
    std::atomic<bool> closed_{};
    std::atomic<std::size_t> queued_{};
};

// One listener, one compression threshold. Producers serialize their flushes
// here. Only the reactor holds sockets, ciphers and the active write buffer.
class Output {
public:
    Output(pace::io_context& io, std::int32_t protocol, const ListenerConfig& config);
    static std::unique_ptr<Outbox> producer(std::shared_ptr<Output> output);

    void attach(std::shared_ptr<ConnectionPeer> peer, std::function<void(bool)> start);
    void detach(ConnId id);
    void disconnect(std::string_view reason);
    void disconnect(ConnId id, std::string_view reason);
    void stop();

    struct Write {
        std::array<Frame, 32> frames;
        std::size_t count{}, bytes{};
        bool last{};
        pace::deadline deadline;
    };
    [[nodiscard]] Write next(ConnId id);
    [[nodiscard]] bool complete(ConnId id, const Write& write);

private:
    class Producer;
    struct Queue {
        std::shared_ptr<ConnectionPeer> peer;
        std::function<void(bool)> start;
        std::deque<Frame> frames;
        bool terminal{}, overflow{};
        pace::deadline closing;
    };

    void enqueue(Queue& q, std::span<const Frame> frames, std::size_t bytes, bool kick, bool overflow);

    pace::io_context& io_;
    const server::Wire wire_;
    const std::int32_t threshold_;
    const std::size_t max_queued_, max_staged_;
    const std::chrono::milliseconds timeout_;
    std::mutex mutex_;
    std::map<ConnId, Queue> queues_;
    bool stopped_{};
};

} // namespace circuit::net

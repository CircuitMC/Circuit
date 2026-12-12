// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// An in-memory network side behind the net/view boundary
// (include/circuit/net/link.hpp), for tests of the game side: no sockets, no
// threads, no encryption. MemoryNetwork keeps, per connection, the frames
// that were flushed to it, in the order the network side would write them.
#include <circuit/net/link.hpp>
#include <circuit/protocol/framing.hpp>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace circuit::test {

class MemoryPeer final : public net::Peer {
public:
    MemoryPeer(net::ConnId id, std::int32_t protocol) : id_(id), protocol_(protocol) {}
    net::ConnId id() const override { return id_; }
    std::int32_t protocol() const override { return protocol_; }
    bool closed() const override { return closed_; }
    std::size_t queued_bytes() const override { return queued_; }

private:
    friend class MemoryNetwork;
    net::ConnId id_;
    std::int32_t protocol_;
    bool admitted_{};
    bool closed_{};
    std::size_t queued_{};
};

// What a flush delivered to one connection.
struct Delivered {
    std::vector<net::Bytes> frames;   // each item's frames, in write order
    std::optional<std::string> kicked; // the reason, when a kick was written
};

class MemoryNetwork final : public net::PlayHost, public net::Inbox {
public:
    explicit MemoryNetwork(std::int32_t compression_threshold = 256) : threshold_(compression_threshold) {}
    std::int32_t threshold() const noexcept { return threshold_; }

    // A connection starts outside play until configuration finishes.
    std::shared_ptr<MemoryPeer> connect(std::int32_t protocol = 772) {
        net::ConnId id;
        if (free_slots_.empty()) {
            id = {0, next_slot_++, 1};
        } else {
            id = free_slots_.back();
            free_slots_.pop_back();
            ++id.generation;
        }
        auto peer = std::make_shared<MemoryPeer>(id, protocol);
        peers_[id] = peer;
        return peer;
    }
    void admit(net::JoinRequest request) override {
        if (!request.peer) return;
        const auto id = request.peer->id();
        const auto peer = peers_.find(id);
        if (peer == peers_.end() || peer->second != request.peer || peer->second->admitted_) return;
        publish(id, std::move(request));
        peer->second->admitted_ = true;
    }
    void receive(net::ConnId from, net::Bytes packet) override {
        const auto peer = peers_.find(from);
        if (peer == peers_.end() || !peer->second->admitted_) return;
        publish(from, std::move(packet));
    }
    void leave(net::ConnId from) override {
        const auto peer = peers_.find(from);
        if (peer == peers_.end()) return;
        if (peer->second->admitted_) publish(from, net::Leave{});
        peer->second->closed_ = true;
        peers_.erase(peer);
        if (from.generation < std::numeric_limits<std::uint32_t>::max()) free_slots_.push_back(from);
    }
    net::InboundBatch take_batch() override { return {cutoff_, std::exchange(events_, {})}; }

    const Delivered& delivered(net::ConnId id) { return delivered_[id]; }

    // An item a flush hands over: frames, or a kick.
    struct Item {
        net::ConnId to;
        net::Frame frames;
        std::optional<std::string> kick;
    };
    void deliver(std::vector<Item> items) {
        for (auto& item : items) {
            const auto peer = peers_.find(item.to);
            if (peer == peers_.end() || !peer->second->admitted_) continue;
            auto& d = delivered_[item.to];
            if (item.kick) {
                d.kicked = *item.kick;
                leave(item.to);
                continue;
            }
            d.frames.push_back(*item.frames);
        }
    }

private:
    void publish(net::ConnId from, auto payload) {
        events_.push_back({cutoff_ + 1, from, std::move(payload)});
        ++cutoff_;
    }

    std::int32_t threshold_;
    std::uint32_t next_slot_{1};
    std::vector<net::ConnId> free_slots_;
    std::uint64_t cutoff_{};
    std::vector<net::InboundEvent> events_;
    std::map<net::ConnId, std::shared_ptr<MemoryPeer>> peers_;
    std::map<net::ConnId, Delivered> delivered_;
};

class MemoryOutbox final : public net::Outbox {
public:
    explicit MemoryOutbox(MemoryNetwork& network) : network_(network) {}
    void send(net::ConnId to, std::span<const std::byte> packet) override { send(to, share(packet)); }
    void send(net::ConnId to, const net::Frame& frames) override { pending_.push_back({to, frames, std::nullopt}); }
    void send(std::span<const net::ConnId> to, const net::Frame& frames) override {
        for (const auto id : to) send(id, frames);
    }
    net::Frame share(std::span<const std::byte> packet) override {
        return std::make_shared<const net::Bytes>(protocol::encode_frame(packet, network_.threshold()));
    }
    void kick(net::ConnId to, std::string_view reason) override { pending_.push_back({to, nullptr, std::string(reason)}); }
    void flush() override { network_.deliver(std::exchange(pending_, {})); }
    std::size_t pending() const noexcept { return pending_.size(); }

private:
    MemoryNetwork& network_;
    std::vector<MemoryNetwork::Item> pending_;
};

} // namespace circuit::test

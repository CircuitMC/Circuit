// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "chunks.hpp"
#include <circuit/net/link.hpp>
#include <limits>
#include <map>
#include <set>

namespace circuit::view {

// One world and protocol, on the simulation thread. Recreate on restore.
// The caller supplies the effective radius after applying client and server
// settings, and sends the respawn before changing a peer's dimension.
class ChunkWatchers {
public:
    explicit ChunkWatchers(const contracts::VersionBundle& bundle,
                           std::size_t soft_limit = std::numeric_limits<std::size_t>::max());

    bool join(std::shared_ptr<net::Peer> peer, contracts::ChunkKey center, std::uint8_t radius);
    void move(net::ConnId id, contracts::ChunkKey center, std::uint8_t radius);
    void leave(net::ConnId id);

    // Once after each advance, also while paused to continue pending batches.
    // Stages packets in order. The service loop owns the flush.
    void publish(const runtime::Engine& engine, net::Outbox& out);
    [[nodiscard]] std::vector<net::ConnId> watchers(contracts::ChunkKey key, std::uint32_t generation) const;

private:
    struct Observer {
        std::shared_ptr<net::Peer> peer;
        contracts::ChunkKey center;
        int radius;
        bool recenter{true};
        bool pending{true};
        std::set<contracts::ChunkKey> known{};
    };

    // A missing column has no generation. Its subscribers wait for a
    // chunk change, without authorizing any packets or polling each tick.
    struct Column {
        std::optional<std::uint32_t> generation;
        std::set<net::ConnId> subscribers;
    };

    void validate(contracts::ChunkKey center, int radius) const;
    void detach(net::ConnId id, contracts::ChunkKey key);
    void refresh(const runtime::Engine& engine, net::Outbox& out);
    void prune(net::ConnId id, Observer& observer, net::Outbox& out);

    using Frames = std::unordered_map<contracts::ChunkKey, net::Frame>;
    void send_batch(Observer& observer, const runtime::Engine& engine, net::Outbox& out, Frames& frames);

    ChunkView chunks_;
    server::Wire wire_;
    std::int32_t protocol_;
    int max_radius_;
    std::size_t soft_limit_;
    std::optional<contracts::Tick> published_;
    std::map<std::pair<std::uint16_t, std::uint32_t>, std::uint32_t> latest_;
    std::map<net::ConnId, Observer> observers_;
    std::unordered_map<contracts::ChunkKey, Column> columns_;
};

} // namespace circuit::view

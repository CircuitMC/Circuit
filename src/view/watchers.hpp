// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "chunks.hpp"
#include <circuit/net/link.hpp>
#include <limits>
#include <map>
#include <set>

namespace circuit::view {

// Offline playback can reproduce the first server's square footprint,
// batch order and biome table without changing the world's tickets.
enum class ChunkProjection : std::uint8_t { current, first_generation };

// One world and protocol, on the simulation thread. Recreate on restore.
// The caller supplies the effective radius after applying client and server
// settings, and sends the respawn before changing a peer's dimension.
class ChunkWatchers {
public:
    explicit ChunkWatchers(const contracts::VersionBundle& bundle,
                           std::size_t soft_limit = std::numeric_limits<std::size_t>::max(),
                           const std::vector<server::RegistryEntries>* standard = nullptr,
                           ChunkProjection projection = ChunkProjection::current,
                           std::string_view flat_biome = default_flat_biome, bool void_preset = false,
                           gameplay::BiomeField::Handle biomes = {}, bool stored_biomes = false);

    [[nodiscard]] bool supports(net::RegistryLayout layout) const { return chunks_.supports(layout); }
    [[nodiscard]] bool standard_registry(net::ConnId id) const {
        const auto observer = observers_.find(id);
        return observer != observers_.end() && observer->second.layout == net::RegistryLayout::standard;
    }
    bool join(std::shared_ptr<net::Peer> peer, contracts::ChunkKey center, std::uint8_t radius,
              net::Outbox* initial = nullptr, net::RegistryLayout layout = net::RegistryLayout::standard);
    void move(net::ConnId id, contracts::ChunkKey center, std::uint8_t radius);
    // A dimension switch puts the new center between the teleport and
    // the environmental packets, ahead of this tick's normal publish.
    void send_center(net::ConnId id, net::Outbox& out);
    void resend(net::ConnId id);
    // Send chunks at the rate the clients report, and wait for their
    // reports. Peers that never report would stop after one batch.
    void pace() { paced_ = true; }
    void received(net::ConnId id, float chunks);
    void resend(net::ConnId id, contracts::ChunkKey key);
    void leave(net::ConnId id);

    // Initial entity candidates come from exactly the snapshots sent to
    // each peer, including batches completed with a paused clock.
    struct Changes {
        std::map<net::ConnId, std::set<contracts::EntityId>> introduced;
        std::set<net::ConnId> forgot;
        std::map<contracts::ChunkKey, std::set<net::ConnId>> delivered;
        std::map<contracts::ChunkKey, std::vector<std::pair<contracts::BlockPos, std::uint8_t>>> beacons;
    };

    // Once after each advance, also while paused to continue pending batches.
    // Stages packets in order. The service loop owns the flush.
    Changes publish(const runtime::Engine& engine, net::Outbox& out);
    // Tells the watchers of a column about its new biomes.
    void send_biomes(const runtime::Engine&, contracts::ChunkKey, net::Outbox&) const;
    [[nodiscard]] bool watching(net::ConnId id, contracts::ChunkKey key) const;
    // Borrow until the next change to subscriptions.
    [[nodiscard]] const std::set<net::ConnId>& audience(contracts::ChunkKey key) const;
    [[nodiscard]] std::vector<net::ConnId> watchers(contracts::ChunkKey key) const;
    [[nodiscard]] std::vector<net::ConnId> watchers(contracts::ChunkKey key, std::uint32_t generation) const;

    void tolerate(const server::Tolerance& tolerance) {
        wire_.tolerate(tolerance);
        chunks_.tolerate(tolerance);
    }

private:
    struct Observer {
        std::shared_ptr<net::Peer> peer;
        contracts::ChunkKey center;
        int radius;
        net::RegistryLayout layout;
        bool recenter{true};
        bool trim{};
        // The next offset, always zero for a pending first-generation batch.
        // Exhausted cameras wait for movement, a resend or a generation change.
        std::optional<std::size_t> next{0};
        std::set<contracts::ChunkKey> known{};
        // Recorded on both official servers: nine chunks first, then what
        // the client asks for, with ten batches under way at most and only
        // one before the first report.
        float rate{9}, quota{};
        int waiting{}, allowed{1};
    };

    // A missing column has no generation. Its subscribers wait for a
    // chunk change, without authorizing any packets or polling each tick.
    struct Column {
        std::optional<std::uint32_t> generation;
        std::set<net::ConnId> subscribers;
    };

    const std::vector<contracts::ChunkPos>& offsets_for(const Observer& observer);
    void validate(contracts::ChunkKey center, std::size_t radius) const;
    void detach(net::ConnId id, contracts::ChunkKey key);
    void refresh(const runtime::Engine& engine, net::Outbox& out, Changes& changes);
    void prune(net::ConnId id, Observer& observer, net::Outbox& out, Changes& changes);

    struct Delivery {
        // Only the encoded sections vary by layout. Both layouts share
        // the same column generation, light baseline and entity snapshot.
        std::array<net::Frame, 2> frames;
        std::vector<contracts::EntityId> entities;
    };
    using Frames = std::unordered_map<contracts::ChunkKey, Delivery>;
    void send_batch(Observer& observer, const runtime::Engine& engine, net::Outbox& out, Frames& frames, Changes& changes);

    ChunkView chunks_;
    server::Wire wire_;
    std::int32_t protocol_;
    ChunkProjection projection_;
    std::vector<std::vector<contracts::ChunkPos>> offsets_;
    std::size_t soft_limit_;
    bool paced_{};
    std::optional<contracts::Tick> published_;
    std::map<std::pair<std::uint16_t, std::uint32_t>, std::uint32_t> latest_;
    std::map<net::ConnId, Observer> observers_;
    std::unordered_map<contracts::ChunkKey, Column> columns_;
};

} // namespace circuit::view

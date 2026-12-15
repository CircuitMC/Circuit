// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include "../server/world_codec.hpp"
#include <circuit/runtime/engine.hpp>
#include <optional>
#include <unordered_map>

namespace circuit::view {

// A complete, unframed clientbound packet, shared by watchers of this
// generation. A light update never introduces a column to a client.
struct ChunkPacket {
    contracts::ChunkKey key;
    std::uint32_t generation;
    protocol::Bytes bytes;
    // Snapshot order for the first visibility check. Empty for light.
    std::vector<contracts::EntityId> entities{};
    std::vector<std::pair<contracts::BlockPos, std::uint8_t>> beacons{};
};

// One per world, on the simulation thread. On restore start a new view.
// Publish light to existing watchers before sending new chunks each tick.
// Forget a column on unload or when its last watcher leaves.
class ChunkView {
public:
    explicit ChunkView(const contracts::VersionBundle& bundle);

    [[nodiscard]] std::optional<ChunkPacket> chunk(const runtime::Engine& engine, contracts::ChunkKey key);
    [[nodiscard]] std::vector<ChunkPacket> light_updates(const runtime::Engine& engine);
    void forget(contracts::ChunkKey key) { sent_.erase(key); }

private:
    struct SentLight {
        std::uint32_t generation;
        contracts::Tick tick;
        server::ColumnLight sections; // trailing full sky sections are implicit
    };

    [[nodiscard]] protocol::Bytes encode(const runtime::ColumnSnapshot& column) const;
    [[nodiscard]] std::optional<runtime::ColumnSnapshot> read(const runtime::Engine& engine, contracts::ChunkKey key) const;

    contracts::VersionBundle bundle_;
    server::Wire wire_;
    server::BlockPalette palette_;
    std::int32_t biome_;
    std::int32_t direct_bits_;
    protocol::Bytes empty_section_;
    std::unordered_map<contracts::ChunkKey, SentLight> sent_;
};

} // namespace circuit::view

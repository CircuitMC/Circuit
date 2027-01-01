// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include "../server/world_codec.hpp"
#include <circuit/gameplay/biomes.hpp>
#include <circuit/net/link.hpp>
#include <circuit/runtime/engine.hpp>
#include <array>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>

namespace circuit::view {

inline constexpr std::string_view default_flat_biome = "minecraft:plains";

constexpr bool valid_registry_layout(net::RegistryLayout layout) {
    return layout == net::RegistryLayout::standard || layout == net::RegistryLayout::minimal;
}

// A complete, unframed clientbound packet, shared by watchers of this
// generation and registry layout. A light update never introduces a column.
struct ChunkPacket {
    contracts::ChunkKey key;
    std::uint32_t generation;
    protocol::Bytes bytes;
    // Snapshot order for the first visibility check. Empty for light.
    std::vector<contracts::EntityId> entities{};
    std::vector<std::pair<contracts::BlockPos, std::uint8_t>> beacons{};
    // The column went out before its light was known, so that no viewer has it.
    bool repairs_light{};
};

// One per world, on the simulation thread. On restore start a new view.
// Publish light to existing watchers before sending new chunks each tick.
// Forget a column on unload or when its last watcher leaves.
class ChunkView {
public:
    explicit ChunkView(const contracts::VersionBundle& bundle,
                       const std::vector<server::RegistryEntries>* standard = nullptr,
                       std::string_view flat_biome = default_flat_biome, bool void_preset = false,
                       gameplay::BiomeField::Handle biomes = {}, bool stored_biomes = false,
                       bool current_projection = true);

    // A connection's layout must allow a later return to the overworld.
    [[nodiscard]] bool supports(net::RegistryLayout layout) const {
        return valid_registry_layout(layout) && (layout == net::RegistryLayout::standard || (!overworld_ && !biomes_ && !stored_biomes_));
    }
    [[nodiscard]] std::optional<ChunkPacket> chunk(
        const runtime::Engine& engine, contracts::ChunkKey key, net::RegistryLayout layout = net::RegistryLayout::standard);
    [[nodiscard]] std::vector<ChunkPacket> light_updates(const runtime::Engine& engine);
    // The biomes of a column whose generator no longer describes them.
    [[nodiscard]] std::optional<protocol::Bytes> biome_update(const runtime::Engine& engine, contracts::ChunkKey key) const;
    void forget(contracts::ChunkKey key) { sent_.erase(key); }
    void tolerate(const server::Tolerance& tolerance) { wire_.tolerate(tolerance); }

private:
    struct SentLight {
        std::uint32_t generation;
        contracts::Tick tick;
        server::ColumnLight sections; // trailing full sky sections are implicit
        bool fallback_sent{}; // a watcher joined without a usable sample
    };

    struct Encoding {
        std::int32_t biome;
        protocol::Bytes empty_section;
    };
    // Neighbourhoods overlap across the batch. Keep only the occupancy
    // verdicts for one tick, never owned snapshots or light arrays.
    struct VoidLighting {
        contracts::Tick tick{};
        std::unordered_map<contracts::ChunkKey, bool> empty;
    };
    struct Biomes;
    void biomes(const runtime::ColumnSnapshot& column, Biomes& found) const;
    [[nodiscard]] bool read_biomes(const runtime::ColumnSnapshot& column, Biomes& found) const;
    [[nodiscard]] bool implicit_light(const runtime::Engine& engine, const runtime::ColumnSnapshot& column);
    [[nodiscard]] protocol::Bytes encode(const runtime::ColumnSnapshot& column, const Encoding& encoding,
                                          bool omit_light) const;
    [[nodiscard]] std::optional<runtime::ColumnSnapshot> read(const runtime::Engine& engine, contracts::ChunkKey key,
                                                              bool light_only = false) const;

    contracts::VersionBundle bundle_;
    server::Wire wire_;
    server::BlockPalette palette_;
    std::int32_t direct_bits_;
    std::array<Encoding, 2> encodings_;
    std::optional<Encoding> overworld_; // non-default biome, standard layout only
    gameplay::BiomeField::Handle biomes_;
    std::array<std::vector<std::int32_t>, contracts::dimension_count> biome_ids_;
    std::int32_t biome_count_{};
    bool stored_biomes_{};
    bool current_v15_{};
    std::unordered_map<std::string, std::int32_t> saved_keys_;
    std::optional<Encoding> nether_, end_;
    std::optional<VoidLighting> void_lighting_;
    std::unordered_map<contracts::ChunkKey, SentLight> sent_;
    // Columns whose last snapshot had no light. A column that loads is a
    // candidate in the next tick anyway. One whose light could not be used
    // may never be, so these are read again until they have a sample.
    std::set<contracts::ChunkKey> unlit_;
};

} // namespace circuit::view

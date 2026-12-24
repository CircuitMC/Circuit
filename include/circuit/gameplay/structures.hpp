// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay {

// A survey selects a start column, not the column containing its
// location offset. Publication is separate from discovery.
struct MapTarget {
    contracts::ChunkPos origin;
    contracts::BlockPos point;
    std::string structure;
    bool operator==(const MapTarget&) const = default;
};

// Structure pieces use inclusive block coordinates, even across columns.
struct StructureBox {
    contracts::BlockPos low, high;
    [[nodiscard]] bool contains(contracts::BlockPos p) const noexcept {
        return low.x <= p.x && p.x <= high.x && low.y <= p.y && p.y <= high.y &&
               low.z <= p.z && p.z <= high.z;
    }
    [[nodiscard]] bool intersects(contracts::ChunkPos p) const noexcept {
        const auto a = contracts::chunk_of(low), b = contracts::chunk_of(high);
        return a.x <= p.x && p.x <= b.x && a.z <= p.z && p.z <= b.z;
    }
    bool operator==(const StructureBox&) const = default;
};

struct StructurePiece {
    std::string id;
    StructureBox box;
    std::int32_t orientation{}, depth{};
    bool spider_corridor{};
    [[nodiscard]] const char* device_key() const noexcept {
        if (spider_corridor) return "hps";
        return device_is_spawner() ? "Mob" : "Chest";
    }
    // The target is inside the footprint even when the origin is elsewhere.
    [[nodiscard]] std::optional<contracts::BlockPos> fortress_device() const noexcept;
    [[nodiscard]] bool device_is_spawner() const noexcept {
        return spider_corridor || id == "minecraft:nemt" || id == "minecraft:shpr";
    }
    // Nether chest flags mark a reservation. Stronghold chests and
    // both spawner families record completion instead.
    [[nodiscard]] bool device_placed_value() const noexcept {
        return device_is_spawner() || id == "minecraft:shcc";
    }
};

struct StructureStart {
    std::string id;
    std::int32_t references{};
    std::vector<StructurePiece> pieces;
    [[nodiscard]] bool valid() const noexcept { return !pieces.empty(); }
    [[nodiscard]] bool contains(contracts::BlockPos) const noexcept;
};

struct StructureReference {
    std::string id;
    std::vector<contracts::ChunkPos> origins;
};

// Each nonempty column owns one immutable, nameless structures compound.
// The typed view is derived from that compound, so template, processor
// and piece-specific fields cannot get out of sync with the index.
class ColumnStructures {
public:
    static constexpr std::size_t max_bytes = 2u << 20, max_keys = 256, max_pieces = 4096;
    static constexpr std::int32_t radius = 8;
    [[nodiscard]] static std::expected<ColumnStructures, std::string> read(
        const contracts::VersionBundle&, contracts::DimensionId, contracts::ChunkPos,
        std::span<const std::byte> bytes);
    [[nodiscard]] bool accepts(std::int32_t protocol, contracts::DimensionId, contracts::ChunkPos) const noexcept;
    [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(data_); }
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;
    [[nodiscard]] std::uint64_t digest() const noexcept;
    [[nodiscard]] std::span<const StructureStart> starts() const noexcept;
    [[nodiscard]] std::span<const StructureReference> references() const noexcept;
    [[nodiscard]] const StructureStart* start(std::string_view id) const noexcept;
    [[nodiscard]] std::expected<ColumnStructures, std::string> claim(
        const contracts::VersionBundle&, const MapTarget&) const;
    // Ship slices may resolve a different height on each decoration pass.
    // Move only the Y fields of a single-piece ship, preserving other starts.
    [[nodiscard]] std::expected<ColumnStructures, std::string> shift_ships(
        const contracts::VersionBundle&, const std::map<std::string, std::int32_t>& heights) const;
    // Igloo sections retain the original TPY. Only their occupied boxes
    // settle. In a partially decorated start, neighbouring pieces can be
    // at different phases. Each list follows the serialized child order.
    using IglooHeights = std::map<std::string, std::vector<std::int32_t>>;
    [[nodiscard]] std::expected<ColumnStructures, std::string> settle_igloos(
        const contracts::VersionBundle&, const IglooHeights&) const;
    // A cluster has up to nine sites, each with up to three layers.
    // Each piece has its own phase. Both its BB and TPY follow the floor.
    static constexpr std::size_t max_ruin_pieces = 9 * 3;
    using RuinHeights = std::map<std::string, std::vector<std::int32_t>>;
    [[nodiscard]] std::expected<ColumnStructures, std::string> settle_ruins(
        const contracts::VersionBundle&, const RuinHeights&) const;
    // A chest flag is consumed and a blaze spawner flag is set exactly
    // once. Indices are unique and strictly increasing within each start.
    using Devices = std::map<std::string, std::vector<std::size_t>>;
    [[nodiscard]] std::expected<ColumnStructures, std::string> settle_devices(
        const contracts::VersionBundle&, const Devices&, contracts::ChunkPos target) const;
    bool operator==(const ColumnStructures&) const noexcept;

private:
    struct Data;
    std::shared_ptr<const Data> data_;
};

// An unfinished column can own starts referenced by a full neighbour
// or carry independent work. Keep the original root and stage until
// generation can safely resume. It is never a loaded gameplay column.
class PendingStructureColumn {
public:
    static constexpr std::size_t max_bytes = 8u << 20, max_columns = 65536, max_total = 512u << 20;
    [[nodiscard]] static std::expected<PendingStructureColumn, std::string> read(
        const contracts::VersionBundle&, contracts::DimensionId, contracts::ChunkPos,
        std::span<const std::byte> bytes);
    [[nodiscard]] bool accepts(std::int32_t protocol, contracts::DimensionId, contracts::ChunkPos) const noexcept;
    [[nodiscard]] std::uint64_t digest() const noexcept;
    [[nodiscard]] std::string_view status() const noexcept;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;
    [[nodiscard]] const ColumnStructures& structures() const noexcept;
    [[nodiscard]] std::expected<PendingStructureColumn, std::string> with_index(
        const contracts::VersionBundle&, const ColumnStructures&) const;
    bool operator==(const PendingStructureColumn&) const noexcept;

private:
    struct Data;
    std::shared_ptr<const Data> data_;
};

// Only columns carrying starts enter this sparse directory. The NBT
// payload is shared with the owning column and may outlive its ticket.
using StructureOrigins = std::map<contracts::ChunkPos, ColumnStructures>;

using PendingStructures = std::map<contracts::ChunkPos, PendingStructureColumn>;

} // namespace circuit::gameplay

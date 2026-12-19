// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/block.hpp>
#include <bitset>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace circuit::gameplay {
struct FlatTree;

// Initial overworld terrain. Resolve the release and material palette once.
// The sampler must be a pure function of the column coordinates and its
// immutable preset. Cells are bottom first, with X varying fastest.
class Terrain {
public:
    using Cells = std::vector<std::uint8_t>;
    using Sample = std::function<Cells(contracts::ChunkPos)>;
    using Handle = std::shared_ptr<const Terrain>;

    // Entry zero always denotes air. All supplied materials occupy solid
    // entries in the order given, beginning at one.
    [[nodiscard]] static std::expected<Handle, std::string> create(
        const contracts::VersionBundle& bundle, std::uint64_t seed,
        std::span<const std::string> materials, Sample sample, BiomeField::Handle biomes = {});

    // The mask addresses roots, not individual trunk or leaf blocks.
    // Heights are first-free offsets above min_y in Z,X order. Zero
    // denotes a missing surface or an entirely full vertical column.
    using TreeMask = std::function<std::bitset<256>(contracts::ChunkPos, std::span<const std::uint16_t, 256>)>;

    // Evaluate the supported tree placement on the original surface,
    // including neighbouring attempts. The sampler owns its source.
    // The optional depth test includes earlier crowns in the same
    // placement stream. The heightmap still targets the original
    // surface or the first cell above the original ocean floor.
    [[nodiscard]] static std::expected<Handle, std::string> with_trees(
        const contracts::VersionBundle& bundle, Handle ground, const FlatTree& tree, TreeMask mask = {},
        std::optional<std::int32_t> max_water_depth = {}, bool ocean_floor = false);

    [[nodiscard]] bool matches(const contracts::VersionBundle& bundle, std::uint64_t seed) const noexcept;
    [[nodiscard]] std::span<const BlockState> palette() const noexcept { return palette_; }
    [[nodiscard]] const BiomeField::Handle& biomes() const noexcept { return biomes_; }
    [[nodiscard]] bool has_trees() const noexcept { return trees_; }
    // A later trunk can displace a previously scheduled leaf in a
    // counted placement. Preserve the original block tick target.
    [[nodiscard]] std::uint32_t covered_leaf_target() const noexcept { return covered_leaf_target_; }
    // Only for a cell that already matches the generated tree. A
    // displaced source can leave a pending water update behind.
    [[nodiscard]] bool displaced_water(contracts::BlockPos pos, BlockState generated) const {
        return displaced_water_ && displaced_water_(pos, generated);
    }
    // Aquifer reactions use the original source fields even across
    // column boundaries. Each caller receives a fresh, local site probe.
    using ContactProbe = std::function<bool(contracts::BlockPos)>;
    using ContactField = std::function<ContactProbe(contracts::ChunkPos)>;
    struct FluidUpdate {
        contracts::BlockPos pos;
        BlockState state;
        bool operator==(const FluidUpdate&) const = default;
    };
    using FluidUpdates = std::vector<FluidUpdate>;
    [[nodiscard]] static std::expected<Handle, std::string> with_fluid_contacts(Handle ground, ContactField field);
    // Only first installation consumes the queue. Regeneration for a
    // saved column uses its persisted queue, even when that queue is empty.
    [[nodiscard]] Cells column(contracts::ChunkPos pos, FluidUpdates* pending = nullptr) const;

private:
    Terrain() = default;
    bool trees_{};
    std::uint32_t covered_leaf_target_{};
    std::string version_;
    std::uint64_t seed_{};
    contracts::WorldShape shape_{};
    std::vector<BlockState> palette_;
    Sample sample_;
    std::function<Cells(contracts::ChunkPos, FluidUpdates*)> contacts_;
    std::function<bool(contracts::BlockPos, BlockState)> displaced_water_;
    BiomeField::Handle biomes_;
};

} // namespace circuit::gameplay

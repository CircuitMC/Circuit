// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block.hpp>
#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace circuit::gameplay {

// Bottom first, starting at the selected overworld's minimum Y. Keep the
// resource location in saves rather than a release's numeric block state.
struct FlatLayer {
    std::string block;
    std::int32_t height{};
    bool operator==(const FlatLayer&) const = default;
};

using FlatLayers = std::vector<FlatLayer>;

// Zero layers in the_void. Its optional start platform is a feature,
// independent of whether the structure override list was written.
struct VoidPreset {
    bool explicit_structure_overrides{};
    bool start_platform{};
    bool operator==(const VoidPreset&) const = default;
};

// Resolve once per generator. The result includes intervening air. Its last
// cell is the spawn surface and must have room above it for a player.
std::expected<std::vector<BlockState>, std::string> expand_flat_layers(
    const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers);

// A straight tree at the upper face of the floor. By default its
// root is the column origin. The in_square modifier chooses an interior
// offset before the two height draws.
struct FlatTree {
    std::string log;
    std::string leaves;
    std::int32_t height{};
    std::int32_t radius{};
    std::int32_t crown_height{};
    std::int32_t height_rand_a{};
    std::int32_t height_rand_b{};
    bool in_square{};

    [[nodiscard]] bool varies() const noexcept { return in_square || height_rand_a != 0 || height_rand_b != 0; }
    bool operator==(const FlatTree&) const = default;
};

// X and Z are local to one column. Y is absolute. A cell accounts for
// every contributing tree, including those rooted in other columns.
using FlatDecorations = std::vector<std::pair<contracts::BlockPos, BlockState>>;
std::expected<FlatDecorations, std::string> flat_decorations(
    const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers, const FlatTree& tree);


// One anchor per column. A contributing shape depends only on the
// root column, the selected data pack and the world seed.
class FlatGrove {
public:
    // Frozen for existing worlds. Later algorithms require a separate
    // generator and must retain version 1 when reopening these columns.
    static constexpr std::uint8_t algorithm = 1;
    static constexpr std::uint8_t square_algorithm = 2;
    static std::expected<FlatGrove, std::string> compile(
        const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers,
        const FlatTree& tree, std::uint64_t seed);
    [[nodiscard]] std::int32_t height(contracts::ChunkPos anchor) const noexcept;
    [[nodiscard]] FlatDecorations column(contracts::ChunkPos pos) const;

private:
    // Spatial trees use the same independent draws and crown shapes,
    // but determine each tree's base from the surrounding surface.
    friend class TerrainTrees;
    FlatGrove() = default;
    std::uint64_t seed_{}, x_weight_{}, z_weight_{};
    std::uint32_t bound_a_{}, bound_b_{};
    std::int32_t base_{}, root_{};
    bool square_{};
    std::array<BlockState, 8> states_{};
    struct Site {
        int x{}, z{};
        std::uint32_t variant{};
    };
    std::vector<std::array<FlatDecorations, 4>> variants_;

    [[nodiscard]] Site sample(std::uint64_t x, std::uint64_t z) const noexcept;
    [[nodiscard]] FlatDecorations scattered_column(contracts::ChunkPos pos) const;
};

} // namespace circuit::gameplay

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
class RandomSequence;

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
    bool blob{}; // randomized corners also need a seed for a fixed trunk

    // Zero denotes an absent modifier. A filter with chance 1 always
    // accepts but consumes one draw before choosing the anchor offset.
    std::int32_t rarity{};
    // A count before in_square repeats placement from the same stream.
    // A count of one produces the original descriptor and draws.
    static constexpr std::int32_t max_attempts = 256;
    std::int32_t attempts{1};

    // In an ordered pool, attempts is the maximum. Choose a count
    // once per source chunk before drawing the first anchor position.
    struct Count {
        std::int32_t value{}, weight{};
        bool operator==(const Count&) const = default;
    };
    static constexpr std::size_t max_choices = max_attempts + 1;
    std::vector<Count> choices{};

    [[nodiscard]] bool varies() const noexcept {
        return attempts != 1 || !choices.empty() || in_square || blob || rarity != 0 || height_rand_a != 0 || height_rand_b != 0;
    }
    bool operator==(const FlatTree&) const = default;
};

// X and Z are local to one column. Y is absolute. A cell accounts for
// every contributing tree, including those rooted in other columns.
using FlatDecorations = std::vector<std::pair<contracts::BlockPos, BlockState>>;
std::expected<FlatDecorations, std::string> flat_decorations(
    const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers, const FlatTree& tree);


// Every proposal depends only on its origin column, the selected data
// pack and the world seed, including when two draws choose the same cell.
class FlatGrove {
public:
    // Frozen for existing worlds. Later algorithms require a separate
    // generator and must retain version 1 when reopening these columns.
    static constexpr std::uint8_t algorithm = 1;
    static constexpr std::uint8_t square_algorithm = 2;
    static constexpr std::uint8_t blob_algorithm = 3;
    static constexpr std::uint8_t square_blob_algorithm = 4;
    static constexpr std::uint8_t rarity_algorithm = 5;
    static constexpr std::uint8_t count_algorithm = 6;
    static constexpr std::uint8_t weighted_algorithm = 7;
    static std::expected<FlatGrove, std::string> compile(
        const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers,
        const FlatTree& tree, std::uint64_t seed);
    // Height of the first proposal, or zero if there is none.
    [[nodiscard]] std::int32_t height(contracts::ChunkPos anchor) const noexcept;
    [[nodiscard]] FlatDecorations column(contracts::ChunkPos pos) const;

private:
    // Spatial trees use the same independent draws and crown shapes,
    // but determine each tree's base from the surrounding surface.
    friend class TerrainTrees;
    FlatGrove() = default;
    std::uint64_t seed_{}, x_weight_{}, z_weight_{};
    std::uint32_t bound_a_{}, bound_b_{};
    std::int32_t base_{}, root_{}, attempts_{1};
    std::vector<FlatTree::Count> choices_;
    std::uint32_t weight_{};
    bool square_{}, blob_{};
    float probability_{};
    std::array<BlockState, 8> states_{};
    struct Site {
        int x{}, z{};
        std::uint32_t variant{};
        std::uint16_t corners{};
        bool absent{};
    };
    std::vector<std::array<FlatDecorations, 4>> variants_;

    [[nodiscard]] RandomSequence stream(std::uint64_t x, std::uint64_t z, unsigned feature = 0) const noexcept;
    [[nodiscard]] std::int32_t draw_count(RandomSequence&) const noexcept;
    [[nodiscard]] Site draw_position(RandomSequence&) const noexcept;
    void draw_shape(RandomSequence&, Site&) const noexcept;
    [[nodiscard]] Site draw_site(RandomSequence&) const noexcept;
    [[nodiscard]] Site sample(std::uint64_t x, std::uint64_t z) const noexcept;
    [[nodiscard]] bool keeps(const Site&, contracts::BlockPos) const noexcept;
    [[nodiscard]] FlatDecorations scattered_column(contracts::ChunkPos pos) const;
};

} // namespace circuit::gameplay

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/block.hpp>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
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

    // Place one supported tree feature per candidate column on the
    // original, unmodified surface. The new sampler owns its source.
    [[nodiscard]] static std::expected<Handle, std::string> with_trees(
        const contracts::VersionBundle& bundle, Handle ground, const FlatTree& tree);

    [[nodiscard]] bool matches(const contracts::VersionBundle& bundle, std::uint64_t seed) const noexcept;
    [[nodiscard]] std::span<const BlockState> palette() const noexcept { return palette_; }
    [[nodiscard]] const BiomeField::Handle& biomes() const noexcept { return biomes_; }
    [[nodiscard]] Cells column(contracts::ChunkPos pos) const;

private:
    Terrain() = default;
    bool trees_{};
    std::string version_;
    std::uint64_t seed_{};
    contracts::WorldShape shape_{};
    std::vector<BlockState> palette_;
    Sample sample_;
    BiomeField::Handle biomes_;
};

} // namespace circuit::gameplay

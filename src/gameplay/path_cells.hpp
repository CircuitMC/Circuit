// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block.hpp>
#include <cstdint>

namespace circuit::gameplay::detail {

// What a block means to a creature that looks for its way, from its collision
// shape and, where the shape does not decide, from its kind. The recordings of
// both official servers behind each kind are named in docs/SIMULATION.md.
enum class PathMatter : std::uint8_t {
    clear,       // nothing in the way
    solid,       // stops a body; one that climbs stands on it
    tall,        // stops a body and cannot be climbed: fences, walls, closed gates
    wooden_door, // closed, opened by hand
    iron_door,   // closed
    rail,        // no creature sets a foot on one
    thorns,      // cactus, berry bushes
    powder,      // powder snow
    honey,
    water,
    lava,
    fire,        // fire, lit campfires, magma, lava cauldrons
    unloaded,
};

struct PathCell {
    PathMatter inside{PathMatter::clear}; // what a body in this cell meets
    PathMatter above{PathMatter::clear};  // the floor of the cell above; clear: none
    PathMatter near{PathMatter::clear};   // what it is to the cells around it
    std::uint8_t top{};                   // height of the shape in sixteenths, at most 16
    bool operator==(const PathCell&) const noexcept = default;
};

// Shapes lower than this do not lift the cell a creature stands in: it walks
// over them inside their own cell and needs no more room for its head.
inline constexpr std::uint8_t low_shape = 8;

[[nodiscard]] PathCell path_cell(BlockState, const contracts::VersionBundle&) noexcept;

} // namespace circuit::gameplay::detail

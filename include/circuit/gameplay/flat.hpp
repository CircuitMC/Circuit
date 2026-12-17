// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block.hpp>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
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

// A deliberately empty flat generator has no surface. Preserve whether
// the saved preset explicitly disabled structures with an empty list.
struct VoidPreset {
    bool explicit_structure_overrides{};
    bool operator==(const VoidPreset&) const = default;
};

// Resolve once per generator. The result includes intervening air. Its last
// cell is the spawn surface and must have room above it for a player.
std::expected<std::vector<BlockState>, std::string> expand_flat_layers(
    const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers);

} // namespace circuit::gameplay

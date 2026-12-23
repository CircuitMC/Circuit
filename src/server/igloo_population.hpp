// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_igloo.hpp"
#include "igloo_resident.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server {
using IglooFactory = std::optional<gameplay::Entity> (*)(
    const protocol::nbt::Tag&, contracts::Vec3, float, gameplay::LevelRandom&, const contracts::VersionBundle&);

// The factory reads the original body but must use the supplied world position and yaw.
inline constexpr IglooFactory igloo_factory = &igloo_resident;

namespace jigsaw {
[[nodiscard]] std::shared_ptr<const IglooPopulation> read_igloo_population(
    const contracts::VersionBundle&, const protocol::nbt::Tag& entities, contracts::BlockPos size, IglooFactory);

// A template may cross a border. Emit each actor in exactly one column,
// determined by the transformed template cell, regardless of owner load order.
void igloo_actors(const contracts::VersionBundle&, std::uint64_t seed, contracts::ChunkPos target,
                  const ShipSlices&, std::vector<gameplay::Entity>&);
} // namespace jigsaw
} // namespace circuit::server

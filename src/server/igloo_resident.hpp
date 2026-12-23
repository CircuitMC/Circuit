// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <optional>
#include <string_view>

namespace circuit::server {
// Structures supply the final foot position and rotated yaw. The owning
// column assigns identity when admitting the generated resident.
[[nodiscard]] std::optional<gameplay::Entity> igloo_resident(
    const protocol::nbt::Tag& body, contracts::Vec3 feet, float yaw, gameplay::LevelRandom& random,
    const contracts::VersionBundle& bundle);

[[nodiscard]] std::optional<gameplay::Entity> village_resident(
    const protocol::nbt::Tag& body, contracts::Vec3 feet, float yaw, gameplay::LevelRandom& random,
    const contracts::VersionBundle& bundle, std::string_view variant);
} // namespace circuit::server

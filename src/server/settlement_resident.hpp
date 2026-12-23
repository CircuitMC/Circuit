// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/nbt.hpp>
#include <optional>

namespace circuit::server {
// For non-villagers in a structure template. The owning column assigns
// identity and commits the actor exactly once, after the piece is clipped.
using SettlementResident = std::optional<gameplay::Entity>(
    const protocol::nbt::Tag& body, contracts::Vec3 feet, float yaw, gameplay::LevelRandom& random,
    const contracts::VersionBundle& bundle);
[[nodiscard]] std::optional<gameplay::Entity> settlement_resident(
    const protocol::nbt::Tag& body, contracts::Vec3 feet, float yaw, gameplay::LevelRandom& random,
    const contracts::VersionBundle& bundle);

SettlementResident equipped_resident;
} // namespace circuit::server

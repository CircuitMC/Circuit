// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::server { class Wire; }

namespace circuit::view {

enum class ZombieType { zombie, drowned, zombified_piglin, husk };
[[nodiscard]] std::optional<ZombieType> zombie_type(std::string_view name);
[[nodiscard]] std::expected<contracts::SpawnZombie, std::string_view> zombie_summon(
    const contracts::VersionBundle&, const server::Wire&, ZombieType, contracts::DimensionId,
    contracts::Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal);

[[nodiscard]] std::optional<contracts::SkeletonSpecies> skeleton_type(std::string_view name);
[[nodiscard]] std::expected<contracts::SpawnSkeleton, std::string_view> skeleton_summon(
    const contracts::VersionBundle&, const server::Wire&, contracts::SkeletonSpecies, contracts::DimensionId,
    contracts::Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal);

} // namespace circuit::view

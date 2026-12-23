// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::server { class Wire; }

namespace circuit::view {

[[nodiscard]] std::optional<contracts::FishSpecies> fish_type(std::string_view name);
[[nodiscard]] std::expected<contracts::SpawnFish, std::string_view> fish_summon(
    const contracts::VersionBundle&, const server::Wire&, contracts::FishSpecies, contracts::DimensionId,
    contracts::Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal);

} // namespace circuit::view

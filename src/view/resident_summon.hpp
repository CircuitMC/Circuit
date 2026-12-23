// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <expected>
#include <span>

namespace circuit::server { class Wire; }

namespace circuit::view {
[[nodiscard]] constexpr bool resident_type(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    return name == "villager" || name == "zombie_villager";
}

[[nodiscard]] std::expected<contracts::SpawnResident, std::string_view> resident_summon(
    const contracts::VersionBundle&, const server::Wire&, std::string_view name, contracts::DimensionId,
    contracts::Vec3 source, std::span<const std::string_view> point, std::string_view literal);
} // namespace circuit::view

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::view {
[[nodiscard]] std::optional<contracts::SetWorldSpawn> shared_spawn(
    std::string_view text, std::span<const std::string_view> args, contracts::Vec3 origin, float yaw, float pitch);

[[nodiscard]] std::optional<contracts::SetPlayerSpawn> personal_spawn(
    std::string_view text, std::span<const std::string_view> args, contracts::Vec3 origin, float yaw, float pitch);

[[nodiscard]] bool rotation_axis(std::string_view token, float base, float& out);

// Resolve three absolute, relative or local axes. Integer horizontal
// coordinates are centered for destinations, but never for offsets.
[[nodiscard]] std::optional<contracts::Vec3> command_point(std::span<const std::string_view> args,
    contracts::Vec3 origin, float yaw, float pitch, bool center = true);
} // namespace circuit::view

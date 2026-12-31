// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <span>

namespace circuit::server {
struct GenerationCommand {
    gameplay::WorldGenerator::Kind kind;
    std::string id;
    std::string target{};
    std::int32_t depth{};
    contracts::BlockPos position{};
};

// Without a source only check syntax, as when loading a function.
[[nodiscard]] std::optional<GenerationCommand> generation_command(
    std::span<const std::string_view>, const contracts::VersionBundle&, std::optional<contracts::Vec3> origin = {},
    float yaw = 0, float pitch = 0);
} // namespace circuit::server

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_error.hpp"
#include "../server/command_target.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::runtime { struct BlockEffects; }
namespace circuit::server { class Wire; }

namespace circuit::view {
// Borrows the selector from the line. Resolve positions again for each fork.
struct CommandEffect {
    enum class Kind { play, stop, particle };
    Kind kind;
    std::string name;
    protocol::Bytes options{}; // of a particle, as its packet has them
    std::optional<std::uint8_t> source;
    std::string_view target;
    contracts::Vec3 position{}, delta{};
    contracts::DimensionId level{};
    float volume{1}, pitch{1}, minimum{}, speed{};
    std::int32_t count{};
    bool force{};
    std::int64_t seed{};
    const gameplay::Scoreboard* scores{};
};

[[nodiscard]] std::optional<command_feedback::CommandError> parse_effect(
    CommandEffect&, std::string_view, std::span<const std::string_view>, std::int32_t protocol, float yaw, float pitch,
    std::optional<contracts::Vec3> local_origin = {}, const protocol::ComponentContext& components = {});

// No value means the plan would exceed its message budget. `reached` is how many players hear or see it.
[[nodiscard]] std::optional<protocol::nbt::Tag> stage_effect(
    const CommandEffect&, const server::Wire&, std::span<const server::CommandPlayer* const>, runtime::BlockEffects&,
    std::int32_t& reached);
} // namespace circuit::view

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>

namespace circuit::gameplay::detail::breeze {

void turn(RuleContext&, Entity&, std::optional<contracts::Vec3> prey);

[[nodiscard]] inline bool jumping(const BreezeState& state) noexcept {
    return state.landing.has_value() && !state.jump_cooldown && !state.inhaling;
}

} // namespace circuit::gameplay::detail::breeze

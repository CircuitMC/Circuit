// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::enderman {

// The caller performs the ordinary target eligibility and line-of-sight
// tests first. A pending gaze is not an attack and expires immediately
// when the player looks away.
[[nodiscard]] bool looking(const PlayerInventory&, Vec3 eyes, Vec3 target) noexcept;
[[nodiscard]] bool accepts(const GroundMobPayload&, contracts::PlayerKey, bool looking) noexcept;
[[nodiscard]] bool attend(Entity&, const std::optional<Presence>&, bool looking, bool seen, double squared);
void disengage(GroundMobPayload&) noexcept;
void handle_block(RuleContext&, EntityId);
void react(RuleContext&, EntityId);

} // namespace circuit::gameplay::detail::enderman

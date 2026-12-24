// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

[[nodiscard]] contracts::Result<std::function<void()>> plan_fishing(
    RuleContext&, const contracts::PlayerFishing&, const AvatarPoses*);
[[nodiscard]] bool fishing_target(const Entity&);
[[nodiscard]] bool line_held(const PlayerInventory&, const contracts::Vec3& hook) noexcept;
void discard_line(RuleContext&, EntityId, contracts::Vec3);
void run_fishing(RuleContext&, EntityId, Entity&);
// Moves a body from outside: false when its record cannot say so.
[[nodiscard]] bool hook_motion(Entity&, contracts::Vec3 velocity);

} // namespace circuit::gameplay::detail

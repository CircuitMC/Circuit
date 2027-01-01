// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/player.hpp>
#include <optional>

namespace circuit::gameplay::detail::tread {

// What a player's feet do to farmland and turtle eggs (survival/landings,
// survival/egg_steps and survival/ground). `floor` is the cell that carries
// the player.
void land(RuleContext&, contracts::BlockPos floor, double distance, contracts::PlayerKey);
// Who sneaks spares the eggs as long as they do not fall on them.
void stand(RuleContext&, contracts::BlockPos floor, bool sneaking);

// The same of creatures, where `mobGriefing` lets them. Small ones spare the fields.
void land(RuleContext&, contracts::EntityId, double distance);
void stand(RuleContext&, const Entity&);

// The farmland under these feet.
[[nodiscard]] std::optional<contracts::BlockPos> field(RuleContext&, contracts::Vec3 feet);

// The dirt that farmland becomes is a pixel higher. Whatever stood in the
// field is lifted onto it. The client of a player hears of it as a relative move.
void lift(RuleContext&, contracts::BlockPos, contracts::PlayerKey except = {});
void lift(RuleContext&, contracts::BlockPos, contracts::PlayerKey, contracts::Vec3 feet);

} // namespace circuit::gameplay::detail::tread

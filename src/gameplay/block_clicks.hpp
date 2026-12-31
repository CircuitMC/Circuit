// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <functional>
#include <optional>

// Clicks on blocks that the older rule sets leave without an effect, as both
// official servers answered them (tests/fixtures/clicks/clicks.txt).
namespace circuit::gameplay::detail::clicks {
using Plan = contracts::Result<std::function<void()>>;

// Berries come off with any click but a sneaking player's use of an item:
// from a sweet berry bush of age 2 one or two, of age 3 one more, which leaves
// age 1; from cave vines one glow berry. Bone meal grows a bush that is not
// full instead.
std::optional<Plan> pick(RuleContext& ctx, const contracts::PlayerUse& use, const ItemStack& held, BlockState clicked);
// Shears stop the growing tip of kelp and of the vines at age 25.
std::optional<Plan> trim(RuleContext& ctx, const contracts::PlayerUse& use, BlockState clicked);
// A compass clicked on a lodestone points to it from then on: the only one of
// a stack in survival itself, else one more compass. What the inventory does
// not take falls from `eyes`.
std::optional<Plan> lock_compass(RuleContext& ctx, const contracts::PlayerUse& use, const ItemStack& held, BlockState clicked,
                                 contracts::Vec3 eyes, std::uint64_t admission);
// What a player in adventure mode cannot change with a click, though it opens
// doors and presses levers.
bool sealed(BlockState clicked);
// Mob heads go on top of a note block; any other click tunes it.
bool tops_note_block(const contracts::PlayerUse& use, const ItemStack& held, BlockState clicked);
// The blocks for tests answer an operator in creative mode with their window.
bool test_window(BlockState clicked);
// A block a command has set joins its neighbors: fences, panes and walls, a
// note block's instrument, chorus, carpets; and what needs support looks for
// it a tick later. Plants that break at once when something beside them
// changes stay where they are set (tests/fixtures/clicks/setting.txt).
// A door's half takes the state of the other half that is there already.
BlockState matched_door(RuleContext& ctx, BlockPos pos, BlockState s);
void join_neighbors(RuleContext& ctx, BlockPos pos);
} // namespace circuit::gameplay::detail::clicks

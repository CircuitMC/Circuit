// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <span>

namespace circuit::gameplay::detail {

// The regional difficulty at a place, from 0 at 2 and below to 1 at 4 and above.
[[nodiscard]] float special_difficulty(RuleContext&, contracts::Vec3 at);

// Enchants some of the pieces that a creature is born with: the weapon in the
// first slot and the armor in the third to the sixth.
void enchant_born(RuleContext&, LevelRandom&, std::span<contracts::ItemStack> gear, float special);
void enchant_born(RuleContext&, LevelRandom&, std::span<contracts::ItemStack> gear, contracts::Vec3 at);

// On Hard some spiders are born with an effect that never ends.
void bless_spider(RuleContext&, Entity&);

// What a land undead is born with beyond its own weapon: armor, enchantments,
// the will to pick up gear and, for the zombie family, to break doors.
void dress_undead(RuleContext&, Entity&);

} // namespace circuit::gameplay::detail

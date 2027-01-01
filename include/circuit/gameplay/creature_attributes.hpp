// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <vector>

namespace circuit::gameplay {

// Gives a creature the attribute list of a saved world, as read and in its
// order, without running any rule of a summon. Payload fields and effects must
// be set before. A modifier that they already stand for becomes a derived one:
// `minecraft:effect.*` of an active effect, and `minecraft:random_spawn_bonus`,
// which moves to the field that the kind has for it. So does the base of
// `spawn_reinforcements`. False leaves the creature as it was: a list beyond
// the limits of SavedAttributes, an attribute the release lacks, or a body
// that has no attributes.
[[nodiscard]] bool import_attributes(Entity&, std::vector<contracts::SavedAttribute>, std::int32_t protocol);

// The list for a saved world. Derived modifiers have their present amount and
// those whose effect is over are gone. Effects, bonuses and attributes that
// were never listed are for the writer of the kind to add, as are the bases
// left empty, which stand for the value of the kind.
[[nodiscard]] std::vector<contracts::SavedAttribute> export_attributes(const Entity&);

} // namespace circuit::gameplay

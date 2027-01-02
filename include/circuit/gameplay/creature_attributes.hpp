// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <optional>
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

// One attribute of a creature as the commands read it. The modifiers include
// those of its effects, its bonuses and what it wears.
struct AttributeReading {
    double base{}, value{};
    std::vector<contracts::AttributeModifier> modifiers{};
};

// The base before any command: of the kind, or of the one creature where each
// has its own. Empty when the kind lacks the attribute or the body has none.
[[nodiscard]] std::optional<double> own_attribute(const Entity&, contracts::AttributeKey, std::int32_t protocol);
[[nodiscard]] std::optional<AttributeReading> read_attribute(const Entity&, contracts::AttributeKey, std::int32_t protocol,
                                                             const GameData*);

// The list after a command. A base of spawn_reinforcements lies in the gear of
// a zombie. False leaves the creature as it was. Health above the new maximum
// is cut.
[[nodiscard]] bool write_base(Entity&, contracts::AttributeKey, std::optional<double>);
[[nodiscard]] bool write_attributes(Entity&, contracts::SavedAttributes);

} // namespace circuit::gameplay

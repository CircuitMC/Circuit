// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/random_sequence.hpp>
#include <optional>
#include <string>
#include <vector>

// The loot of mobs whose table a data pack replaced, and what enchantments
// make of the experience of a kill. The tables of the game itself are written
// out where each kind dies.
namespace circuit::gameplay::detail::mob_loot {

struct Kill {
    bool credited{}; // a player killed it, or wounded it lately
    // The main hand of that player.
    const contracts::ItemStack* weapon{};
    int looting{};
    bool smelts{};
    bool direct{}; // the blow was the player's own
    bool archer{}; // a skeleton's arrow
};

// The key and the state a table leaves behind. A table without a sequence of
// its own has no key and draws from the stream of the body.
struct Rolled {
    std::vector<contracts::ItemStack> stacks;
    std::string key;
    SequenceIdHash hash{};
    RandomSequence next{};
};

[[nodiscard]] bool replaced(const RuleContext&, EntityKind);
// `earlier` is a death of the same kind in the same action, not yet
// committed. A table Circuit cannot read gives nothing; it never falls back
// to the drops of the game.
[[nodiscard]] Rolled roll(RuleContext&, const Entity& body, const Kill&, const Rolled* earlier, LevelRandom& local);
void commit(RuleContext&, const Rolled&);

[[nodiscard]] int experience(const RuleContext&, EntityKind, int points, const contracts::ItemStack* weapon, LevelRandom& local);
// How many orbs the one to three points of an animal can become.
[[nodiscard]] unsigned animal_orbs(const RuleContext&, EntityKind, const contracts::ItemStack* weapon);

} // namespace circuit::gameplay::detail::mob_loot

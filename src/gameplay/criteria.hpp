// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/player.hpp>
#include <string_view>
#include <vector>

// Facts for the advancement triggers whose rule takes more than one line at
// the place where it happens (phase3-20261223/packs/advancement_triggers).
namespace circuit::gameplay::detail::criteria {

// What a condition can read of a creature: its kind, variant, age, place
// and gear as they are now.
[[nodiscard]] Criterion::Actor describe(const Entity&, std::string_view role = {});
// The same for the entity that the event itself names.
void name(Criterion&, const Entity&);
[[nodiscard]] Criterion about(std::string_view trigger, const Entity&);

// The seat of a creature that its owner tells to sit or to stand.
[[nodiscard]] std::optional<std::pair<contracts::PlayerKey, bool>> seat(const Entity&);
// Adds the parents of a young animal, an egg or a pregnancy.
void parents(Criterion&, const Entity& parent, const Entity& partner);
// An arrow's victims, with those of the same flight that it killed before.
[[nodiscard]] std::vector<Criterion::Actor> shot_down(RuleContext&, const Entity& arrow, Criterion::Actor last, contracts::EntityId);

// A player's item lost durability. `after` is what is left in its place:
// nothing, or another item, when it broke.
void worn(RuleContext&, contracts::PlayerKey, const contracts::ItemStack& before, const contracts::ItemStack& after);

// Takes points of durability that enchantments did not spare from a held or
// worn item, and records its slot. True when it changed.
bool wear_slot(RuleContext&, PlayerInventory&, std::uint8_t slot, std::int32_t points = 1);

// What a use of a block saw before it acted.
struct BlockUse {
    BlockState clicked{}, beside{};
    contracts::ItemStack held{};
};
[[nodiscard]] BlockUse before_use(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&);
// A block that answered by itself, or an item used on it.
void used_block(RuleContext&, const contracts::PlayerUse&, const BlockUse& before);

// The players around a crafter that made `recipe`.
void crafted(RuleContext&, contracts::BlockPos crafter, std::string_view recipe, std::vector<contracts::ItemStack> parts);

// A thrown item in the hands of a creature.
void given(RuleContext&, const Entity& item, const Entity& taker);
// A thrown item in a player's inventory.
void received(RuleContext&, const Entity& item, contracts::PlayerKey taker);

// A lightning bolt that is about to vanish.
void struck(RuleContext&, const Entity& bolt);

} // namespace circuit::gameplay::detail::criteria

// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::test {
namespace {
using contracts::ComponentPatch;
using contracts::ItemStack;
namespace items = gameplay::items;

CIRCUIT_TEST("removing a stack limit leaves one item and removing maximum damage disables durability") {
    for (int version : {769, 772}) {
        ItemStack stone{items::stone, 1};
        ItemStack pick{items::diamond_pickaxe, 1};
        require(items::max_stack(stone) == 64 && items::max_damage(pick) == 1561, "unmodified item defaults");
        stone.components = ComponentPatch::make(version, {}, {1}, {});
        require(items::max_stack(stone) == 1, "the removed maximum does not fall back to 64");
        pick.components = ComponentPatch::make(version, {}, {2}, {});
        require(items::max_damage(pick) == 0 && items::max_stack(pick) == 1, "only durability removed");
        pick.components = ComponentPatch::make(version, {{1, {std::byte{8}}}}, {2}, {.max_stack_size = 8, .max_damage = {}});
        require(items::max_stack(pick) == 8 && items::max_damage(pick) == 0, "a stackable pick without durability");
        stone.components = ComponentPatch::make(version, {{2, {std::byte{20}}}}, {1}, {.max_stack_size = {}, .max_damage = 20});
        require(items::max_stack(stone) == 1 && items::max_damage(stone) == 20, "a durable stone without a stack size");
        pick.components = ComponentPatch::make(version, {}, {6, 8}, {});
        require(items::max_damage(pick) == 1561 && items::max_stack(pick) == 1, "name and lore are independent");
    }
}
} // namespace
} // namespace circuit::test

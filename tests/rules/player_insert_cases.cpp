// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace {
using namespace circuit;
using namespace circuit::contracts;
namespace items = gameplay::items;
using gameplay::player::insert;
using circuit::test::require;

CIRCUIT_TEST("inventory preview fills compatible held stacks before hotbar and backpack") {
    gameplay::PlayerInventory bag{};
    bag.slots[9] = {items::arrow, 32};
    bag.slots[36] = {items::arrow, 63};
    bag.slots[40] = {items::arrow, 62};
    bag.slots[45] = {items::arrow, 63};
    require(insert(bag, {items::arrow, 3}, 40).empty() && bag.slots[40].count == 64 &&
            bag.slots[45].count == 64 && bag.slots[36].count == 63 && bag.slots[9].count == 32,
            "the two hands take priority");
    require(insert(bag, {items::arrow, 34}, 40).empty() && bag.slots[36].count == 64 &&
            bag.slots[9].count == 64 && bag.slots[37] == ItemStack{items::arrow, 1},
            "merge existing stacks before allocating an empty slot");
    const ItemStack damaged{items::bow, 1, 10};
    require(insert(bag, damaged, 40).empty() && bag.slots[38] == damaged,
            "damaged items use the next free hotbar slot");
}

CIRCUIT_TEST("inventory preview returns all overflow with components intact and never grows the window") {
    gameplay::PlayerInventory bag{};
    for (int slot = 9; slot < 45; ++slot) bag.slots[slot] = {items::arrow, 63};
    const auto patch = ComponentPatch::make(772, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
    bag.slots[10].components = patch;
    require(insert(bag, {items::arrow, 3, 0, patch}, 36) == ItemStack{items::arrow, 2, 0, patch} &&
            bag.slots[10].count == 64 && bag.slots[36].count == 63 && bag.slots[45].empty(),
            "no merge across different components or allocation in the offhand");
    const auto prior = bag.slots;
    for (const auto slot : {0, 35, 45, 255}) {
        const ItemStack stack{items::arrow, 2};
        require(insert(bag, stack, static_cast<std::uint8_t>(slot)) == stack, "invalid hotbar slot");
    }
    for (ItemStack bad : {ItemStack{items::bow, 2}, ItemStack{items::arrow, 65},
                          ItemStack{items::arrow, 1, 1}, ItemStack{65535, 1}})
        require(insert(bag, bad, 36) == bad, "invalid input stack");
    require(bag.slots == prior, "failed validation has no side effects");
}
} // namespace

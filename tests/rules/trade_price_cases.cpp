// SPDX-License-Identifier: AGPL-3.0-only
// Which offers of a villager a save takes.
#include "../support/check.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/village.hpp>

namespace {
using namespace circuit;
using contracts::ItemStack;

gameplay::VillageState seller(ItemStack buy, ItemStack second, ItemStack sell) {
    gameplay::VillageState v;
    v.profile.data.job = contracts::Profession::librarian;
    v.profile.data.level = 4;
    v.profile.offers.push_back({.buy = buy, .second = second, .sell = sell, .max_uses = 12, .xp = 30, .price_multiplier = .05f});
    return v;
}
} // namespace

CIRCUIT_TEST("a librarian who asks for two writable books can be saved") {
    const ItemStack books{gameplay::items::writable_book, 2}, emerald{gameplay::items::emerald, 1};
    test::require(seller(books, {}, emerald).valid(false), "two books as the price");
    test::require(seller(emerald, books, emerald).valid(false), "two books as the second price");
    test::require(!seller(emerald, {}, books).valid(false), "what is sold is one stack");
    test::require(!seller({gameplay::items::emerald, contracts::max_stack_size + 1}, {}, emerald).valid(false), "no price above the largest stack");
}

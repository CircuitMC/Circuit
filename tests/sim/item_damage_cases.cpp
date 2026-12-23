// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::test {
namespace {
using contracts::ComponentPatch;
using contracts::ItemStack;
namespace items = gameplay::items;

ItemStack limited(int version, std::uint16_t item) {
    auto patch = ComponentPatch::make(version, {{2, {std::byte{20}}}}, {1},
                                      {.max_stack_size = {}, .max_damage = 20});
    return {item, 1, 0, std::move(patch)};
}

void reversible(const ItemStack& stack, int version, std::optional<std::int32_t> raw) {
    const auto parts = items::split_damage(stack);
    require(parts && parts->damage == raw, "wire damage delta");
    ItemStack copy{stack.item, stack.count, 0, parts->rest};
    require(items::assign_damage(copy, version, raw) && copy == stack, "split and assign are inverses");
    std::vector<std::byte> bytes;
    contracts::write_patch(bytes, stack.components);
    std::span<const std::byte> rest(bytes);
    const auto patch = contracts::read_patch(rest);
    require(patch && rest.empty() && *patch == stack.components, "stored component bytes");
}

CIRCUIT_TEST("a damage component may be absent, inherited as zero, set to zero or independent of a wear limit") {
    for (int version : {769, 772}) {
        ItemStack steel{items::flint_and_steel, 1};
        const auto pristine = steel;
        require(items::raw_damage(steel) == 0 && items::assign_damage(steel, version, 0) && steel == pristine,
                "inherited zero needs no patch");
        reversible(steel, version, {});
        require(items::set_damage(steel, 8) && steel.damage == 8 && steel.components.empty(), "ordinary wear");
        reversible(steel, version, 8);
        steel = {items::flint_and_steel, 1, 0, ComponentPatch::make(version, {}, {3}, {})};
        const auto removed = steel;
        require(!items::has_damage(steel) && !items::set_damage(steel, 8) &&
                !items::assign_damage(steel, version, 0) && steel == removed, "removal suppresses wear");
        reversible(steel, version, {});
        steel.components = ComponentPatch::make(version, {}, {2}, {});
        require(items::has_damage(steel) && items::raw_damage(steel) == 0 && !items::set_damage(steel, 1),
                "the inherited damage survives a removed maximum");
        require(items::assign_damage(steel, version, 5) && !steel.damage && items::raw_damage(steel) == 5,
                "the original value remains on inert items");
        reversible(steel, version, 5);

        auto stone = limited(version, items::stone);
        const auto absent = stone;
        require(!items::has_damage(stone) && !items::set_damage(stone, 1), "a maximum alone does not imply damage");
        require(items::assign_damage(stone, version, 0) && items::raw_damage(stone) == 0 && !stone.same_kind(absent),
                "explicit zero distinguishes otherwise equal items");
        reversible(stone, version, 0);
        const auto zero = stone;
        require(items::set_damage(stone, 2) && stone.damage == 2 && stone.components == absent.components &&
                items::set_damage(stone, -3) && stone == zero, "repair restores explicit zero");
        ItemStack inert{items::stone, 1};
        require(items::assign_damage(inert, version, 0) && items::has_damage(inert), "explicit zero without a limit");
        reversible(inert, version, 0);
    }
}

CIRCUIT_TEST("damage selectors and saved items retain the raw Int until the next effective wear or repair") {
    for (int version : {769, 772}) {
        for (auto item : {items::flint_and_steel, items::stone}) {
            const auto base = limited(version, item);
            for (const auto raw : {20, 21, 100, 65535, 65536, INT32_MAX}) {
                auto stack = base;
                require(items::assign_damage(stack, version, raw) && items::valid_damage(stack) &&
                        items::raw_damage(stack) == raw && stack.damage == 20, "clamped effective damage");
                reversible(stack, version, raw);
                auto normalized = stack;
                require(items::set_damage(normalized, INT32_MAX) && items::raw_damage(normalized) == 20 &&
                        normalized.components == base.components, "writing the same effective value normalizes raw damage");
                require(items::set_damage(stack, stack.damage - 5) && stack.damage == 15 &&
                        items::raw_damage(stack) == 15 && stack.components == base.components, "one-quarter repair");
                reversible(stack, version, 15);
            }
        }
    }
}

CIRCUIT_TEST("wear and hand predictions share component presence, exhaustion and unbreakable rules") {
    for (int version : {769, 772}) {
        auto stone = limited(version, items::stone);
        require(!items::wear_limit(stone) && !items::apply_wear(stone, 1), "no inherited damage");
        require(items::assign_damage(stone, version, 0) && items::wear_limit(stone) == 20 &&
                !items::apply_wear(stone, 0) && items::apply_wear(stone, 19) && stone.damage == 19 &&
                items::apply_wear(stone, 1) && stone.empty(), "explicit wear becomes active and breaks at the limit");
        auto steel = limited(version, items::flint_and_steel);
        require(items::assign_damage(steel, version, INT32_MAX) && items::apply_wear(steel, INT32_MAX) &&
                steel.empty(), "a large charge on an exhausted stack never wraps");
        steel = {items::flint_and_steel, 1, 0, ComponentPatch::make(version, {}, {3}, {})};
        require(!items::wear_limit(steel) && !items::apply_wear(steel, 1), "no wear after removing damage");
        std::vector<std::byte> value;
        if (version == 769) value.push_back(std::byte{1});
        steel.components = ComponentPatch::make(version, {{4, value}}, {}, {});
        require(!items::wear_limit(steel) && !items::apply_wear(steel, 1) && !steel.empty(), "unbreakable");
    }
}

CIRCUIT_TEST("stack normalization refuses noncanonical deltas and effective damage beyond the counter width atomically") {
    for (int version : {769, 772}) {
        const auto base = limited(version, items::stone);
        auto stack = base;
        require(!items::assign_damage(stack, 770, 5) && !items::assign_damage(stack, version == 769 ? 772 : 769, 5) &&
                !items::assign_damage(stack, version, -1) && stack == base, "bad protocols and negative values");
        const auto malformed = [&](std::initializer_list<unsigned> bytes, std::uint16_t counter) {
            std::vector<std::byte> value;
            for (auto b : bytes) value.push_back(static_cast<std::byte>(b));
            auto damaged = base;
            damaged.components = ComponentPatch::make(version, {{2, {std::byte{20}}}, {3, value}}, {1},
                                                      base.components.typed());
            damaged.damage = counter;
            const auto saved = damaged;
            require(!items::valid_damage(damaged) && !items::split_damage(damaged) &&
                    !items::set_damage(damaged, 1) && damaged == saved, "invalid raw damage remains untouched");
        };
        malformed({}, 0);
        malformed({128}, 0);
        malformed({128, 0}, 0);
        malformed({0, 1}, 0);
        malformed({255, 255, 255, 255, 8}, 20);
        malformed({21}, 19);
        malformed({19}, 19);
        auto wide = ItemStack{items::flint_and_steel, 1, 0, ComponentPatch::make(
            version, {{2, {std::byte{128}, std::byte{128}, std::byte{4}}}}, {},
            {.max_stack_size = {}, .max_damage = 65536})};
        const auto original = wide;
        require(!items::assign_damage(wide, version, 65536) && wide == original &&
                items::assign_damage(wide, version, 65535) && !items::set_damage(wide, 0) && wide.damage == 65535,
                "a wide saved limit never narrows a counter");
        reversible(wide, version, 65535);
    }
}
} // namespace
} // namespace circuit::test

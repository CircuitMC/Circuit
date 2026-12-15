// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <cmath>

namespace {
using namespace circuit::gameplay;
using circuit::test::require;
using attributes::Attribute;

CIRCUIT_TEST("player combat attributes apply creative reach, sprinting, held equipment and effects") {
    PlayerInventory inv;
    const auto base = player::attributes(inv);
    const auto get = [](const player::Attributes& attrs, Attribute a) -> const attributes::Instance& {
        return attrs[static_cast<unsigned>(a)];
    };
    for (const auto& entry : base)
        require(entry.modifiers.empty() && attributes::value(entry) == attributes::base(entry.attribute), "bare player");
    auto& p = inv.avatar.emplace();
    p.held = 2;
    p.game_mode = 1;
    p.sprinting = true;
    inv.slots[36] = {items::by_name("minecraft:iron_axe").value(), 1};
    inv.slots[38] = {items::by_name("minecraft:iron_sword").value(), 1};
    inv.slots[8] = {items::by_name("minecraft:iron_boots").value(), 1};
    living::give(p.living, effects::id("strength").value(), {1, 200});
    living::give(p.living, effects::id("speed").value(), {0, 100});
    const auto attrs = player::attributes(inv);
    const auto gear = living::equipped(inv.slots, p.held);
    for (const auto& entry : attrs)
        require(attributes::value(entry) == living::attribute(p.living, entry.attribute, gear, true, true), "same effective value");
    require(attributes::value(get(attrs, Attribute::block_interaction_range)) == 5 &&
            attributes::value(get(attrs, Attribute::entity_interaction_range)) == 5, "creative ranges");
    require(attributes::value(get(attrs, Attribute::attack_damage)) == 12 &&
            std::abs(attributes::value(get(attrs, Attribute::attack_speed)) - 1.6) < 1e-6, "weapon plus strength");
    require(get(attrs, Attribute::movement_speed).modifiers.size() == 2, "sprint and speed");
    require(attributes::value(get(attrs, Attribute::armor)) == 2 &&
            get(attrs, Attribute::armor_toughness).modifiers.size() == 1 &&
            get(attrs, Attribute::knockback_resistance).modifiers.empty(), "armor sends zero toughness");
}

CIRCUIT_TEST("player combat digging combines active effects and slot-specific enchantments") {
    PlayerInventory inv;
    const auto none = player::dig_effects(inv);
    require(none.haste == -1 && none.fatigue == -1 && !none.efficiency && none.submerged == 0.2f, "defaults");
    auto& p = inv.avatar.emplace();
    p.held = 1;
    inv.slots[37] = {items::by_name("minecraft:iron_pickaxe").value(), 1};
    inv.slots[5] = {items::by_name("minecraft:iron_helmet").value(), 1};
    living::give(p.living, effects::id("haste").value(), {1, 40});
    living::give(p.living, effects::id("conduit_power").value(), {2, 40});
    living::give(p.living, effects::id("mining_fatigue").value(), {0, 40});
    GameData data;
    data.enchantments_of = [](const auto&, bool) {
        return std::vector<std::pair<std::uint32_t, int>>{{7, 3}, {8, 1}};
    };
    auto& pick = data.enchantment_effects[7];
    pick.slots = enchantments::slot_bit(equipment::Slot::mainhand);
    auto& efficiency = pick.attributes.emplace_back();
    efficiency.attribute = Attribute::mining_efficiency;
    efficiency.ids[0] = "efficiency/mainhand";
    efficiency.amount.kind = enchantments::LevelValue::Kind::levels_squared;
    efficiency.amount.a = 1;
    auto& helmet = data.enchantment_effects[8];
    helmet.slots = enchantments::slot_bit(equipment::Slot::head);
    auto& aqua = helmet.attributes.emplace_back();
    aqua.attribute = Attribute::submerged_mining_speed;
    aqua.ids[5] = "aqua_affinity/head";
    aqua.amount.a = 4;
    aqua.operation = attributes::Operation::add_multiplied_base;
    const auto dig = player::dig_effects(inv, &data);
    require(dig.haste == 2 && dig.fatigue == 0 && dig.efficiency == 10 && dig.submerged == 1, "combined dig modifiers");
    p.held = 0;
    require(player::dig_effects(inv, &data).efficiency == 0, "inactive enchantment outside the selected hand");
}
} // namespace

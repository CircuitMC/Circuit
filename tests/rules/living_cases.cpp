// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/player.hpp>
#include <cmath>
#include <limits>

namespace {
using namespace circuit::gameplay;
using namespace circuit::gameplay::living;
using circuit::test::require;
using attributes::Attribute;

std::uint8_t id(std::string_view name) { return effects::id(name).value(); }

EffectTick tick(LivingState& state) {
    begin_tick(state);
    const auto result = tick_effects(state);
    finish_tick(state);
    return result;
}

CIRCUIT_TEST("living: a blocked hit starts the clock of 1.21.4 alone") {
    for (const int protocol : {769, 772}) {
        LivingState s;
        living::block(s, protocol);
        // survival/guards: four points of magic in the same turn hurt in both
        // releases, but only the newer one shows a fresh wound.
        const auto next = hurt(s, Harm::magic, 4);
        require(s.health == 16 && next.fresh == (protocol == 772) && s.hurt_cooldown == 20, "the hit after the block");
    }
}

CIRCUIT_TEST("living: instant damage, regeneration, poison and a single death in the observed order") {
    // client/effects_heal, both target versions. Only the rule-visible state.
    LivingState s;
    require(give(s, id("instant_damage"), {0, 1}), "instant damage");
    tick(s);
    require(s.health == 14 && s.hurt_cooldown == 20 && s.effects.empty(), "a six point hit before the effect ends");
    give(s, id("instant_damage"), {0, 1});
    tick(s);
    require(s.health == 14 && s.hurt_cooldown == 19, "same damage inside cooldown");
    for (int i = 0; i < 30; ++i) tick(s);
    give(s, id("regeneration"), {0, 200});
    tick(s);
    require(s.health == 15, "immediate first heal");
    for (int i = 1; i < 200; ++i) tick(s);
    require(s.health == 18 && s.effects.empty(), "three more heals with a 50 tick interval");
    give(s, id("poison"), {2, 20});
    for (int i = 0; i < 20; ++i) tick(s);
    require(s.health == 16, "cooldown filters the middle poison hit");
    for (int i = 0; i < 20; ++i) tick(s);
    give(s, id("wither"), {4, 600});
    int hits = 0;
    for (int i = 0; !s.dead && i < 300; ++i) {
        const auto hp = s.health;
        const auto result = tick(s);
        hits += hp > s.health;
        require(result.death == (s.dead ? std::optional{Harm::wither} : std::nullopt), "death cause");
    }
    require(s.dead && hits == 16 && valid(s), "wither is lethal");
    heal(s, 10);
    require(s.health == 0 && !hurt(s, Harm::magic, 6).applied && !give(s, id("speed"), {0, 20}), "no second death or revival");
}

CIRCUIT_TEST("living: stronger damage in one tick takes only the raw excess") {
    LivingState s;
    const auto first = hurt(s, Harm::fall, 4);
    require(first.fresh && first.health_lost == 4 && s.hurt_cooldown == 20 && s.last_hurt == 4, "fresh fall");
    const auto ignored = s;
    require(!hurt(s, Harm::magic, 3).applied && s == ignored, "weaker hit");
    const auto other = hurt(s, Harm::magic, 7);
    require(other.applied && !other.fresh && other.health_lost == 3 && s.health == 13 && s.last_hurt == 7, "difference");
    for (int i = 0; i < 9; ++i) tick(s);
    require(!hurt(s, Harm::magic, 7).applied && s.hurt_cooldown == 11, "last protected tick");
    tick(s);
    require(hurt(s, Harm::magic, 2).fresh && s.health == 11, "new hit at exactly ten");
}

CIRCUIT_TEST("living: armor, effects, protection and absorption use the same rules for either owner") {
    std::array<circuit::contracts::ItemStack, circuit::contracts::player_slots> slots{};
    slots[5] = {items::by_name("minecraft:iron_helmet").value(), 1};
    slots[6] = {items::by_name("minecraft:diamond_chestplate").value(), 1};
    slots[38] = {items::by_name("minecraft:iron_sword").value(), 1};
    PlayerAvatar p;
    p.game_mode = 0;
    p.held = 2;
    const auto worn = equipped(slots, p.held);
    LivingState mob;
    require(attribute(mob, Attribute::armor, worn) == 10 && attribute(mob, Attribute::armor_toughness, worn) == 2, "armor in its slots");
    require(attribute(p.living, Attribute::attack_damage, worn) == 6, "selected hand");
    require(attribute(mob, Attribute::armor) == 0, "no stale modifier when unequipped");
    const auto player_hit = hurt(p.living, Harm::lava, 1, worn);
    const auto mob_hit = hurt(mob, Harm::lava, 1, worn);
    require(player_hit == mob_hit && p.living == mob && mob.health == 20.0f - 0.616f &&
            player_hit.armor_wear == 1 && player_hit.fire && player_hit.exhaustion == 0.1f, "same damage and wear");
    LivingState s;
    give(s, id("resistance"), {0, 30});
    give(s, id("absorption"), {0, 30});
    const auto hit = hurt(s, Harm::magic, 6, worn, {.protection = 4});
    require(hit.armor_wear == 0 && hit.absorbed == 4 && s.health == 20.0f - (4.0320005f - 4.0f),
            "resistance first, then enchantments and absorption");
    require(amplifier(s, id("absorption")) == 0, "the spent effect remains until its tick");
    tick(s);
    require(!amplifier(s, id("absorption")), "spent absorption removed");
    require(damage_rule(Harm::lava) == "fireDamage" && damage_rule(Harm::magic).empty(), "world rules by cause");
}

CIRCUIT_TEST("living: hidden levels count down and attribute caps apply at tick end") {
    LivingState s;
    const auto boost = id("health_boost");
    give(s, boost, {0, 5});
    give(s, boost, {1, 2});
    heal(s, 10);
    require(s.health == 28, "second level");
    tick(s);
    begin_tick(s);
    (void)tick_effects(s);
    require(amplifier(s, boost) == 0 && s.effects.front().levels.front().duration == 3 && s.health == 28,
            "weaker effect returns before the health cap");
    finish_tick(s);
    require(s.health == 24, "cap fell");
    clear(s, boost);
    finish_tick(s);
    require(s.health == 20, "base cap");
    give(s, id("absorption"), {0, 10});
    give(s, id("absorption"), {1, 1});
    require(hurt(s, Harm::fall, 7).absorbed == 7 && s.absorption == 1, "extra hearts used");
    tick(s);
    require(s.absorption == 4, "returning level restores its minimum");
    give(s, id("hunger"), {1, 1});
    give(s, id("saturation"), {2, 1});
    const auto result = tick(s);
    require(result.exhaustion == 0.01f && result.nutrition == 3, "final effect tick precedes hunger");
}

CIRCUIT_TEST("living: damage immunities precede cooldown and armor wear") {
    LivingState s;
    give(s, id("fire_resistance"), {0, 1});
    const auto before = s;
    require(!hurt(s, Harm::in_fire, 1).applied && !hurt(s, Harm::freeze, 1, {}, {.enabled = false}).applied &&
            !hurt(s, Harm::fall, 1, {}, {.immune = true}).applied && !hurt(s, Harm::void_, 4, {}, {.game_mode = 3}).applied &&
            !hurt(s, Harm::magic, 1, {}, {.game_mode = 1}).applied && s == before, "immunity has no side effects");
    tick(s);
    require(hurt(s, Harm::lava, 4).fresh && s.health == 16, "expired immunity");
    require(hurt(s, Harm::kill, 40, {}, {.game_mode = 3}).lethal, "kill reaches spectators");
}

CIRCUIT_TEST("living: restore checks finite vitals and ordered effects, including hidden levels") {
    PlayerAvatar p;
    require(valid(p), "new player");
    const auto hp = p.living.health;
    p.living.health = std::numeric_limits<float>::quiet_NaN();
    require(!valid(p), "NaN health");
    p.living.health = hp;
    p.held = 9;
    require(!valid(p), "bad held index");
    p.held = 8;
    p.living.effects = {{id("poison"), {{2, 12}, {1, 0}}}};
    require(valid(p), "expired hidden level is valid");
    p.living.effects.front().levels.front().duration = 0;
    require(!valid(p), "shown level needs time");
    p.living.effects.front().levels.front().duration = effects::infinite;
    p.living.effects.push_back(p.living.effects.front());
    require(!valid(p), "duplicate effect");
    p.living.effects.clear();
    require(!give(p.living, 255, {0, 1}) && !give(p.living, 1, {256, 1}) && p.living.effects.empty(), "invalid effect");
}

CIRCUIT_TEST("ender pearl damage obeys the fall rule without landing damage or armor wear") {
    constexpr auto pearl = Harm::ender_pearl;
    require(player::damage_type(pearl) == "minecraft:ender_pearl" && damage_rule(pearl) == "fallDamage",
            "the packet and the damage switch use distinct names");
    std::array<circuit::contracts::ItemStack, circuit::contracts::player_slots> slots{};
    slots[6] = {items::netherite_chestplate, 1};
    slots[8] = {items::netherite_boots, 1};
    const auto gear = equipped(slots, 0);
    LivingState life;
    require(!hurt(life, pearl, 5, gear, {.game_mode = 1}).applied &&
            !hurt(life, pearl, 5, gear, {.enabled = false}).applied && life == LivingState{}, "disabled hits do not start immunity");
    const auto hit = hurt(life, pearl, 5, gear, {.game_mode = 2});
    require(hit.fresh && !hit.armor_wear && life.health == 15, "adventure takes five even in netherite");
    for (auto [prior, health] : {std::pair{2, 15}, {5, 15}, {8, 12}}) {
        LivingState before;
        require(hurt(before, Harm::magic, prior).fresh, "initial damage");
        const auto again = hurt(before, pearl, 5);
        require(!again.fresh && before.health == health, "only a positive difference bypasses the cooldown");
    }
    LivingState resistant;
    give(resistant, id("resistance"), {0, 200});
    const auto reduced = hurt(resistant, pearl, 5, gear, {.protection = 16});
    require(reduced.fresh && std::abs(resistant.health - 18.56f) < 1e-5f, "combined protection and resistance");
    LivingState shield;
    give(shield, id("absorption"), {1, 200});
    require(hurt(shield, pearl, 5).absorbed == 5 && shield.absorption == 3 && shield.health == 20,
            "absorption precedes ordinary health");
}

CIRCUIT_TEST("mob attacks use physical armor, resistance and the ordinary hurt cooldown") {
    constexpr auto mob = Harm::mob_attack;
    static_assert(static_cast<unsigned>(mob) == 21);
    require(player::damage_type(mob) == "minecraft:mob_attack" && damage_rule(mob).empty(),
            "attack damage is independent of fall and fire switches");
    LivingState plain;
    require(hurt(plain, mob, 2).fresh && !hurt(plain, mob, 2).applied &&
            !hurt(plain, mob, 3).fresh && plain.health == 17, "only the stronger excess gets through");
    LivingState armored;
    std::array<circuit::contracts::ItemStack, circuit::contracts::player_slots> slots{};
    slots[6] = {items::netherite_chestplate, 1};
    const auto gear = equipped(slots, 0);
    const auto hit = hurt(armored, mob, 2, gear, {.game_mode = 2});
    require(hit.fresh && hit.armor_wear == 1 && armored.health > 18 && armored.health < 20, "adventure armor absorbs a bite");
    LivingState protected_life;
    give(protected_life, id("resistance"), {0, 200});
    require(hurt(protected_life, mob, 2, gear, {.protection = 4}).fresh &&
            protected_life.health > armored.health, "resistance and protection reduce the rest");
    LivingState immune;
    require(!hurt(immune, mob, 2, gear, {.game_mode = 1}).applied && immune == LivingState{}, "creative is immune");
}
} // namespace

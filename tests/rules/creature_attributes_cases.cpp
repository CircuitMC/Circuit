// SPDX-License-Identifier: AGPL-3.0-only
// The saved attributes of living creatures: the list, its value, and the
// places that use it.
#include "../support/check.hpp"
#include "../../src/gameplay/zombie_combat.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/gameplay/creature_attributes.hpp>
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <limits>

namespace {
using namespace circuit::gameplay;
using circuit::contracts::AttributeModifier;
using circuit::contracts::SavedAttribute;
using circuit::contracts::SavedAttributes;
using circuit::test::require;
using enum circuit::contracts::AttributeKey;
using enum circuit::contracts::AttributeOperation;

Entity of(EntityKind kind) {
    Entity e(kind);
    if (e.has_ground_body()) (void)e.hostile_mob();
    if (animal_species(kind)) {
        e.seeded = e.animal().no_gravity = e.animal().timers.no_ai = true;
        if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 6000;
    }
    return e;
}

CIRCUIT_TEST("a saved attribute list keeps its order and refuses what it cannot keep exactly") {
    namespace contracts = circuit::contracts;
    for (std::size_t i = 0; i < contracts::attribute_keys; ++i) {
        const auto key = static_cast<contracts::AttributeKey>(i);
        const auto name = contracts::attribute_name(key);
        require(contracts::attribute_key(name) == key && contracts::attribute_key("minecraft:" + std::string(name)) == key &&
                contracts::attribute_exists(key, 772), "name");
    }
    require(!contracts::attribute_key("minecraft:generic.scale") && !contracts::attribute_exists(camera_distance, 769), "release");

    const std::vector<SavedAttribute> list{{scale, .5, {}}, {armor, {}, {}},
        {max_health, 20., {{"ev:m", 24., add_value}, {"ev:a/b", -.5, add_multiplied_total}}}};
    const auto kept = SavedAttributes::make(list);
    require(kept && std::ranges::equal(kept->entries(), list) && kept->find(armor) && !kept->find(luck), "as read");
    require(SavedAttributes::make({})->empty() && SavedAttributes{} == *SavedAttributes::make({}), "no allocation for none");

    const auto refused = [](std::vector<SavedAttribute> entries) { return !SavedAttributes::make(std::move(entries)); };
    constexpr auto nan = std::numeric_limits<double>::quiet_NaN();
    require(refused({{scale, 1., {}}, {scale, 2., {}}}) && refused({{scale, nan, {}}}) &&
            refused({{scale, 1., {{"ev:m", nan, add_value}}}}) &&
            refused({{scale, 1., {{"ev:m", 1., add_value}, {"ev:m", 2., add_value}}}}) &&
            refused({{scale, 1., {{"ev:m", 1., static_cast<contracts::AttributeOperation>(3)}}}}) &&
            refused({{static_cast<contracts::AttributeKey>(35), 1., {}}}), "malformed");
    for (const auto* id : {"", "m", ":m", "ev:", "EV:m", "ev:m:n", "e/v:m"})
        require(refused({{scale, 1., {{id, 1., add_value}}}}), "resource id");
    SavedAttribute many{scale, 1., {}};
    for (std::size_t i = 0; i < SavedAttributes::max_modifiers; ++i)
        many.modifiers.push_back({"ev:m" + std::to_string(i), 1., add_value});
    require(!refused({many}), "the limit itself");
    many.modifiers.push_back({"ev:more", 1., add_value});
    require(refused({many}) && refused({{scale, 1., {{"ev:" + std::string(SavedAttributes::max_id, 'a'), 1., add_value}}}}),
            "beyond the limit nothing is cut");
}

CIRCUIT_TEST("an attribute adds, multiplies the sum and then multiplies the total within its range") {
    SavedAttributes none;
    require(none.value(max_health, 20.) == 20. && none.value(max_health, 2000.) == 1024. && none.value(armor, -3.) == 0., "range");
    auto a = *none.with_modifier(follow_range, {"ev:total", 1., add_multiplied_total});
    a = *a.with_modifier(follow_range, {"ev:half", .5, add_multiplied_base});
    a = *a.with_modifier(follow_range, {"ev:four", 4., add_value});
    a = *a.with_modifier(follow_range, {"ev:quarter", .25, add_multiplied_base});
    require(a.value(follow_range, 16.) == (16. + 4.) * 1.75 * 2., "three operations");
    require(a.value(follow_range, 16., std::array{circuit::contracts::AttributeTerm{2., add_value}}) == 22. * 1.75 * 2., "terms join their operation");
    const auto based = *a.with_base(follow_range, 6.);
    require(based.value(follow_range, 16.) == 10. * 1.75 * 2. && a.value(follow_range, 16.) == 70., "a copy has the base");
    const auto changed = *a.with_modifier(follow_range, {"ev:half", 0., add_multiplied_base});
    require(changed.entries()[0].modifiers[1].id == "ev:half" && changed.entries()[0].modifiers.size() == 4 &&
            a.without_modifier(follow_range, "ev:half").entries()[0].modifiers.size() == 3 &&
            a.without_modifier(armor, "ev:half") == a, "replaced in place, removed or left alone");
}

CIRCUIT_TEST("import finds each bonus and effect one place and export lists it once") {
    for (const auto kind : {EntityKind::zombie, EntityKind::skeleton, EntityKind::creeper, EntityKind::spider, EntityKind::cod,
                            EntityKind::endermite, EntityKind::cow, EntityKind::horse}) {
        auto e = of(kind);
        require(e.set_splash_effects({{4, {{1, 340, false, true, true}}}}), "strength");
        const std::vector<SavedAttribute> list{
            {attack_damage, 3., {{"ev:m", .1, add_value}, {"minecraft:effect.strength", 6., add_value},
                                 {"minecraft:effect.weakness", -4., add_value}}},
            {follow_range, 35., {{"minecraft:random_spawn_bonus", .0625, add_multiplied_base}}}, {luck, {}, {}}};
        const auto before = e;
        require(!import_attributes(e, {{scale, 1., {}}, {scale, 1., {}}}, 772) && !import_attributes(e, {{camera_distance, 1., {}}}, 769) &&
                e == before, "refused without a trace");
        require(import_attributes(e, list, 772) && export_attributes(e) == list && !entity_payload_fault(e), "round trip");
        const auto& damage = e.saved_attributes().find(attack_damage)->modifiers;
        require(!damage[0].derived && damage[1].derived && !damage[2].derived, "only the active effect is derived");
        require(e.saved_attributes().find(follow_range)->modifiers[0].derived, "the bonus is in its field");
        auto copy = of(kind);
        require(copy.restore_fields(kind, e.fields()) && copy == e, "projection");
        auto other = e;
        require(other.set_saved_attributes(*e.saved_attributes().with_base(luck, 0.)) && other != e, "listed with a base differs");
        require(e.set_splash_effects({}) && export_attributes(e)[0].modifiers.size() == 2, "an effect that ended is gone");
        require(e.set_saved_attributes({}) && e.saved_attributes().empty(), "none");
    }
    auto item = of(EntityKind::item);
    require(!import_attributes(item, {{scale, 1., {}}}, 772) &&
            !item.set_saved_attributes(*SavedAttributes::make({{scale, 1., {}}})), "only the living");
    auto zombie = of(EntityKind::zombie);
    require(import_attributes(zombie, {{spawn_reinforcements, .0875, {{"minecraft:reinforcement_caller_charge", -.05, add_value}}}}, 772) &&
            zombie.undead().loadout.get().reinforcements == .0875 &&
            zombie.attribute(spawn_reinforcements, .0875) == .0875 - .05 &&
            export_attributes(zombie)[0].base == .0875, "the chance of reinforcements has one base");
}

CIRCUIT_TEST("saved attributes act on the combat of an undead together with what it wears") {
    auto e = of(EntityKind::zombie);
    e.tick_count = 1;
    UndeadProfile gear;
    gear.equipment[0] = {items::iron_sword, 1};
    gear.equipment[4] = {items::netherite_chestplate, 1};
    gear.knockback_bonus = .03;
    require(e.undead().loadout.set(gear), "gear");
    const auto plain = detail::zombie_combat(e);
    require(import_attributes(e, {{attack_damage, 3., {}}, {armor, 2., {}}, {armor_toughness, {}, {}},
                                  {knockback_resistance, 0., {{"minecraft:random_spawn_bonus", .03, add_value}}}}, 772), "its own values");
    const auto same = detail::zombie_combat(e);
    require(same.damage == plain.damage && same.armor == plain.armor && same.toughness == plain.toughness &&
            same.knockback_resistance == plain.knockback_resistance, "saving the ordinary bases changes nothing");
    require(import_attributes(e, {{attack_damage, 10., {{"ev:m", 1., add_multiplied_total}}}, {armor, 0., {}},
                                  {knockback_resistance, 1., {}}}, 772), "another base");
    const auto strong = detail::zombie_combat(e);
    require(strong.damage == (10.f + plain.damage - 3.f) * 2.f && strong.armor == plain.armor - 2.f &&
            detail::push_resistance(e) == 1., "the sword and the piece are added to it");
    auto golem = of(EntityKind::creeper);
    require(detail::push_resistance(golem) == 0. && import_attributes(golem, {{knockback_resistance, .75, {}}}, 772) &&
            detail::push_resistance(golem) == .75, "a creature without gear");
}

CIRCUIT_TEST("a raised limit allows more health and a wound takes it away again") {
    namespace contracts = circuit::contracts;
    for (unsigned raw = 1; raw < entity_kind_count; ++raw) {
        auto e = of(static_cast<EntityKind>(raw));
        if (!e.living_body()) continue;
        const auto own = e.own_health();
        require(own > 0 && e.maximum_health() == own, "the limit of the kind");
        const auto put = [&](float hp) {
            if (animal_species(e.kind)) return e.set_animal_health(hp, 0);
            (e.undead_family() ? e.undead().health : e.fish_family() ? e.fish().health :
             e.kind == EntityKind::endermite ? e.endermite().health : e.hostile_mob().health) = hp;
            return !entity_payload_fault(e);
        };
        auto bare = e;
        require(import_attributes(e, {{max_health, own + 24., {}}}, 772) && e.maximum_health() == own + 24.f && put(own + 24.f) &&
                put(own + .5f) && put(own) && put(own + 7.25f), "up to the new limit");
        const auto raised = e;
        auto copy = of(e.kind);
        require(copy.restore_fields(e.kind, e.fields()) && copy == e, "raised health comes back from the fields");
        require(!put(own + 24.5f), "and no further");
        e = raised;
        require(e.set_saved_attributes({}) && !entity_payload_fault(e), "without the attribute it falls to the limit");
        if (animal_species(e.kind)) require(e.animal_health() == own && !e.raised_health(), "livestock");
    }
    auto cow = of(EntityKind::cow);
    require(!cow.set_animal_health(12, 0) && import_attributes(cow, {{max_health, 44., {}}}, 772) && cow.set_animal_health(44, 0) &&
            cow.animal_health() == 44 && !cow.animal().injury.damage, "raised");
    cow.animal().injury.hurt_time = 10;
    require(cow.set_animal_health(41, 3) && cow.animal_health() == 41 && cow.set_animal_health(8.5f, 3) &&
            cow.animal_health() == 8.5f && !cow.raised_health() && !entity_payload_fault(cow), "through the limit of its kind");

    for (const bool above : {false, true}) {
        contracts::AnimalStrike hit{{7}, {}, false, 44.f, 41.5f, contracts::strike::hit | contracts::strike::fresh, {.5, 0, .5}, above};
        contracts::TraceRecord result{{1, contracts::Phase::commands, 1, 1}, contracts::TraceKind::hostile_hurt, {}, 7,
                                      hit.health_bits(), hit.result_bits()};
        auto key = result.key;
        ++key.seq;
        const contracts::TraceRecord sound{key, contracts::TraceKind::animal_strike_sound, {}, contracts::double_bits(.5),
                                           contracts::double_bits(0.), contracts::double_bits(.5)};
        const auto read = contracts::strike::melee_pair(result, sound, contracts::TraceKind::hostile_hurt);
        require(read.has_value() == above && (!read || *read == hit), "a strike says that the health was raised");
        hit.before = 20.f;
        hit.after = 19.f;
        result.b = hit.health_bits();
        require(contracts::strike::melee_pair(result, sound, contracts::TraceKind::hostile_hurt).has_value() != above, "and only then");
    }
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../sim/species_scene.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/world_operation.hpp>
#include <circuit/gameplay/game_data.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::test::species;

Entity& calf(WorldDump& state, double y) {
    auto& body = put(state, EntityKind::cow, {feet.x, y, feet.z});
    body.animal().no_gravity = false;
    body.animal().activity.origin = animal::BreedOrigin::born;
    body.animal().timers.age = -120;
    return body;
}

CIRCUIT_TEST("a wound reports health at impact even when regeneration runs in the same turn") {
    for (const auto game : games) for (const bool landing : {false, true}) {
        Scene scene(game);
        auto state = scene.step({place({56, 63, 8}, blocks::stone())});
        auto& body = calf(state, landing ? 64.125 : -135.);
        const auto id = body.id;
        if (landing) {
            body.velocity.y = -.5;
            body.fall_distance = 6;
            require(body.set_animal_health(7.f, 3.f), "injured before the fall");
        }
        require(body.set_splash_effects({{effects::id("regeneration").value(), {{9, 200}}}}), "heal every turn");
        scene.save(state);
        state = scene.step();
        const auto* now = entity_in(state, id);
        const auto hits = of_kind(scene.strict->events(), landing ? TraceKind::animal_fall_hurt : TraceKind::animal_void_hurt);
        require(now && hits.size() == 1 && hits.front().a == id.value, "one wound for the calf");
        const auto& hit = hits.front();
        if (landing)
            require(hit.c == 8 && read_animal_health(hit.b) == now->animal_health(), "healing precedes the fall");
        else
            require(hit.c == 10 && hit.b == 6 && now->animal_health() == 7, "healing follows the void hit");
        scene.save(state);
    }
}

CIRCUIT_TEST("a landing wound replaces an imported hurt display") {
    for (const auto game : games) {
        Scene scene(game);
        auto state = scene.step({place({56, 63, 8}, blocks::stone())});
        auto& body = calf(state, 64.125);
        const auto id = body.id;
        body.velocity.y = -.5;
        body.fall_distance = 6;
        require(body.set_animal_traits({.mobile = true}), "mobile calf from a region");
        body.animal().restored_hurt = 8;
        scene.save(state);
        state = scene.step();
        const auto* now = entity_in(state, id);
        require(now && now->on_ground && now->animal().injury.landed &&
                now->animal().injury.hurt_time == 10 && !now->animal().restored_hurt, "only the fresh wound remains");
        scene.save(state);
    }
}

CommandBody harm(const Entity& body, float amount) {
    StoredPlacement action{{1, 64, 1}, {1, 64, 1}, 0, false, {}, {}};
    action.return_only = true;
    DamageAction hit{{body.id, body.uuid.high, body.uuid.low, level}, amount, "minecraft:mob_attack"};
    hit.direct = hit.cause = BoundActor{{}, visitor.hi, visitor.lo, level};
    action.operation = std::move(hit);
    return action;
}

CIRCUIT_TEST("a refused command wound has no source, push or player credit") {
    for (const auto game : games) for (const auto kind : {EntityKind::zombie, EntityKind::skeleton,
                                                         EntityKind::wither, EntityKind::armadillo}) {
        Scene scene(game);
        auto state = scene.with_player();
        auto& body = put(state, kind, {56.5, 64., 10.}, 42, true);
        const auto id = body.id;
        if (body.undead_family()) body.undead().invulnerable = true;
        else if (kind == EntityKind::wither) {
            body.mob().health = 100.f;
            std::get<WitherData>(body.mob().edit_equipped().profile.data).invulnerable = 100;
        } else {
            body.mob().health = 12.f;
            wildlife::as<wildlife::Armadillo>(body.mob().edit_equipped().profile).state = 2;
            body.mob().hurt_time = 6;
            body.mob().activity.last_hit = 1.f;
        }
        scene.save(state);
        state = scene.step({harm(body, 2.f)});
        const auto* now = entity_in(state, id);
        require(now && of_kind(scene.strict->events(), TraceKind::command_wound).empty(), "no announced source");
        require(now->velocity == Vec3{} && !now->animal_attacker().present() &&
                !(now->undead_family() ? now->undead().player_credit : now->mob().player_credit), "no hit side effects");
        scene.save(state);
    }
}

CIRCUIT_TEST("a stronger command wound takes over a zero point window without another push") {
    for (const auto game : games) for (const auto kind : {EntityKind::cow, EntityKind::endermite,
                                                         EntityKind::skeleton, EntityKind::skeleton_horse}) {
        Scene scene(game);
        auto state = scene.with_player();
        auto& body = put(state, kind, {56.5, 64., 10.}, 42, true);
        const auto id = body.id;
        if (kind == EntityKind::cow) body.animal().snow_contact = 6;
        else if (kind == EntityKind::endermite) body.endermite().hurt_time = 6;
        else if (kind == EntityKind::skeleton) body.undead().spawn_guard = 6;
        else body.mob().spawn_guard = 6;
        scene.save(state);
        state = scene.step({harm(body, 2.f)});
        const auto* now = entity_in(state, id);
        require(now && now->velocity == Vec3{}, "no second knockback");
        if (kind == EntityKind::cow)
            require(now->animal_health() == 8 && now->animal().injury.hurt_time == 5, "the snowball window continues");
        else if (kind == EntityKind::endermite)
            require(now->endermite().health == 6 && now->endermite().hurt_time == 5, "zero does not block a stronger hit");
        else if (kind == EntityKind::skeleton)
            require(now->undead().spawn_guard == 5 && now->undead().activity.last_hit == 2, "protected archer");
        else
            require(now->mob().spawn_guard == 5 && now->mob().activity.last_hit == 2, "protected mount");
        scene.save(state);
    }
}

CIRCUIT_TEST("a wound before a mount's first turn respects its rolled maximum") {
    for (const auto game : games) for (const auto kind : {EntityKind::horse, EntityKind::donkey}) {
        Scene scene(game);
        auto state = scene.with_player();
        auto& body = put(state, kind, {56.5, 64., 10.}, 42, true);
        const auto id = body.id;
        std::get<MountData>(body.mob().edit_equipped().profile.data).maximum = 22.;
        require(body.mob().health == 53.f, "initial summon health");
        scene.save(state);
        state = scene.step({harm(body, 1.f)});
        const auto* now = entity_in(state, id);
        require(now && now->mob().health > 0 && now->mob().health <= 22.f && now->mob().activity.last_hit == 1.f,
                "accepted wound with a valid remaining health");
        scene.save(state);
    }
}

CIRCUIT_TEST("the raw amount of a resisted wound expires before a new wound in the same turn") {
    for (const auto game : games) for (const bool landing : {false, true}) {
        Scene scene(game);
        auto state = scene.step({place({56, 63, 8}, blocks::stone())});
        auto& body = landing ? calf(state, 64.125) : put(state, EntityKind::endermite, feet, 42, true);
        const auto id = body.id;
        if (landing) {
            body.velocity.y = -.5;
            body.fall_distance = 6;
            body.animal().injury.hurt_time = 1;
            require(body.set_animal_health(10.f, 10.f), "previously resisted");
        } else {
            body.endermite().hurt_time = 1;
            body.endermite().activity.last_hit = 8.f;
            require(body.set_splash_effects({{effects::id("wither").value(), {{9, 200}}}}), "a wither pulse");
        }
        require(body.set_animal_effect_profile({.expired_poison = {}, .high_hit = 12.f}), "raw hit above maximum health");
        scene.save(state);
        state = scene.step();
        const auto* now = entity_in(state, id);
        require(now && !now->animal_effect_profile().high_hit, "the old impact is gone");
        if (landing) require(now->animal().injury.landed && now->animal().injury.hurt_time == 10, "fresh fall");
        else require(now->endermite().health == 7 && now->endermite().hurt_time == 10, "fresh pulse");
        scene.save(state);
    }
}

CIRCUIT_TEST("a fully resisted command wound must fit the saved raw amount") {
    for (const auto game : games) for (const auto kind : {EntityKind::cow, EntityKind::endermite}) {
        Scene scene(game);
        auto state = scene.with_player();
        auto& body = put(state, kind, {56.5, 64., 10.}, 42, true);
        const auto id = body.id;
        require(body.set_splash_effects({{effects::id("resistance").value(), {{4, 200}}}}), "complete Resistance");
        scene.save(state);
        state = scene.step({harm(body, 4294967296.f)});
        const auto* now = entity_in(state, id);
        require(now && !now->animal_attacker().present() && !now->animal_effect_profile().high_hit &&
                of_kind(scene.strict->events(), TraceKind::command_wound).empty(), "refuse before credit or feedback");
        state = scene.step({harm(*now, 2147483648.f)});
        now = entity_in(state, id);
        require(now && now->animal_effect_profile().high_hit == 2147483648.f, "the largest storable hit still lands");
        scene.save(state);
    }
}

CIRCUIT_TEST("a wither pulse adds to a snowball wound without reopening protection") {
    for (const auto game : games) for (const auto kind : {EntityKind::cow, EntityKind::endermite}) {
        Scene scene(game);
        auto state = scene.step();
        auto& body = put(state, kind, feet, 42, true);
        const auto id = body.id;
        if (kind == EntityKind::cow) body.animal().snow_contact = 6;
        else body.endermite().hurt_time = 6;
        require(body.set_splash_effects({{effects::id("wither").value(), {{9, 200}}}}), "a pulse on each turn");
        scene.save(state);
        state = scene.step();
        const auto* now = entity_in(state, id);
        const auto cues = of_kind(scene.strict->events(), TraceKind::animal_arrow_sound);
        require(now && cues.size() == 1 && (cues.front().c & 1024U), "the hit adds to an earlier one");
        if (kind == EntityKind::cow)
            require(now->animal_health() == 9 && now->animal().injury.hurt_time == 5, "one point in the original window");
        else require(now->endermite().health == 7 && now->endermite().hurt_time == 5, "one point in the original window");
        scene.save(state);
        scene.step();
        require(of_kind(scene.strict->events(), TraceKind::animal_magic_hurt).empty(), "an equal pulse does not add again");
    }
}

CIRCUIT_TEST("an arrow wound gives surviving endermites and undead the compatible ammunition effects") {
    for (const auto game : games) for (const auto kind : {EntityKind::endermite, EntityKind::zombie, EntityKind::skeleton})
        for (const bool spectral : {false, true}) {
            Scene scene(game);
            auto state = scene.step();
            const auto id = put(state, kind, feet, 42, true).id;
            auto& arrow = put(state, EntityKind::arrow, {55.5, 64.15, 8.5});
            arrow.velocity.x = 1.25;
            arrow.arrow().shot = PlayerArrow{visitor, false, false};
            arrow.arrow().shot->projectile = {spectral ? items::spectral_arrow : items::tipped_arrow, 1};
            const auto slow = effects::id("slowness").value();
            const auto poison = effects::id("poison").value();
            auto data = std::make_shared<GameData>();
            data->arrow_effects_of = [=](const ItemStack& stack) -> std::optional<GameData::ArrowEffects> {
                if (stack.item != items::tipped_arrow) return {};
                return GameData::ArrowEffects{{{slow, {0, 80}}, {poison, {0, 40}}}};
            };
            scene.options.data = data;
            scene.open(state);
            state = scene.step();
            const auto* now = entity_in(state, id);
            std::vector<effects::Effect> expected;
            if (spectral) expected.push_back({effects::id("glowing").value(), {{0, 200}}});
            else {
                expected.push_back({slow, {{0, 80}}});
                if (kind == EntityKind::endermite) expected.push_back({poison, {{0, 40}}});
            }
            require(now && now->animal_effects() == expected, "one dose at impact, no poison on undead");
            scene.save(state);
        }
}
} // namespace

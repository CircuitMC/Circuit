// SPDX-License-Identifier: AGPL-3.0-only
#include "../sim/species_scene.hpp"
#include <circuit/contracts/animal_health.hpp>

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
} // namespace

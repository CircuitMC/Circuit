// SPDX-License-Identifier: AGPL-3.0-only
// A creature that the scale attribute made larger than its kind is met
// wherever its box reaches, also far from its feet.
#include "species_scene.hpp"
#include <circuit/gameplay/creature_attributes.hpp>

namespace circuit::test::species {
namespace {
// How far a cow of scale one goes in a turn that begins inside a large one.
double pushed(std::string_view game, double scale, double apart, bool command) {
    rt::EngineOptions flat;
    flat.overworld_floor_y = 63;
    Scene scene(game, 2, flat);
    auto state = scene.strict->dump();
    const auto cow = [&](double x) -> Entity& {
        auto& e = put(state, EntityKind::cow, {x, 64, 8.5});
        e.animal().no_gravity = false;
        e.animal().timers.no_ai = false;
        e.on_ground = true;
        e.tick_count = 200;
        e.animal().activity.origin = gameplay::animal::BreedOrigin::wild_cow;
        return e;
    };
    const auto small = cow(40.5 + apart).id;
    auto& large = cow(40.5);
    const auto target = large.uuid;
    if (!command) require(gameplay::import_attributes(large, {{AttributeKey::scale, scale, {}}}, scene.bundle.protocol), "its size");
    scene.open(state);
    if (command) {
        StoredPlacement change{{40, 64, 8}, {40, 64, 8}, 0, false, {}, {}};
        change.return_only = true;
        change.operation = SetAttribute{{{}, target.high, target.low, level}, AttributeKey::scale, SetAttribute::Write::base_set, scale};
        scene.step({change});
    } else scene.step();
    for (int i = 0; i < 2; ++i) scene.step();
    return scene.strict->entity(level, small)->position.x - 40.5 - apart;
}

CIRCUIT_TEST("a cow is pushed in its own turn too by a cow whose middle is far away") {
    for (const auto game : games)
        for (const bool command : {false, true}) {
            // Both lie inside the large one. From the nearer one even the old
            // search saw it.
            const auto usual = pushed(game, 16., 1.5, command), far = pushed(game, 16., 6., command);
            require(usual > .02 && std::abs(far - usual) < usual * .2, std::format("{} {}: {:.4f} far from the middle, {:.4f} near", game, command, far, usual));
        }
}
} // namespace
} // namespace circuit::test::species

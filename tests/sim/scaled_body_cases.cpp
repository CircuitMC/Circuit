// SPDX-License-Identifier: AGPL-3.0-only
// A creature that the scale attribute made larger than its kind is met
// wherever its box reaches, also far from its feet (creatures/large_bodies).
#include "species_scene.hpp"
#include <circuit/gameplay/creature_attributes.hpp>

namespace circuit::test::species {
namespace {
struct Pair : Scene {
    EntityId large{}, other{};
    Pair(std::string_view game, EntityKind kind, double apart, double height, bool command)
        : Scene(game, 2, [] { rt::EngineOptions o; o.overworld_floor_y = 63; return o; }()) {
        constexpr double scale = 16.;
        auto state = strict->dump();
        auto& cow = ground_cow(state, 40.5);
        cow.velocity = {};
        large = cow.id;
        const BoundActor target{cow.id, cow.uuid.high, cow.uuid.low, level};
        if (!command) require(gameplay::import_attributes(cow, {{AttributeKey::scale, scale, {}}}, bundle.protocol), "its size");
        if (kind == EntityKind::cow) {
            // As summoned: it has pushed itself away in its first turn and
            // does not know the ground yet.
            auto& small = ground_cow(state, 40.5 + apart);
            small.velocity = {.05f, -.0784, 0};
            small.on_ground = false;
            other = small.id;
        }
        else {
            auto& shot = put(state, kind, {40.5 + apart, 64. + height, 8.5});
            shot.snowball().thrown = SnowballThrow{{17, 20}};
            shot.velocity = {-1.5, 0, 0};
            other = shot.id;
        }
        open(state);
        if (!command) return;
        StoredPlacement change{{40, 64, 8}, {40, 64, 8}, 0, false, {}, {}};
        change.return_only = true;
        change.operation = SetAttribute{target, AttributeKey::scale, SetAttribute::Write::base_set, scale};
        step({change});
    }
    static Entity& ground_cow(WorldDump& state, double x) {
        auto& e = put(state, EntityKind::cow, {x, 64, 8.5});
        e.animal().no_gravity = false;
        e.on_ground = true;
        e.tick_count = 200;
        e.animal().activity.origin = gameplay::animal::BreedOrigin::mobile;
        return e;
    }
};

CIRCUIT_TEST("a cow of scale sixteen pushes a cow anywhere inside it in the turns of both") {
    // The same on both releases at 1.5, 3, 5 and 6.5 blocks.
    constexpr std::array way{.1, .2910, .4953, .7068};
    for (const auto game : games)
        for (const bool command : {false, true})
            for (const double apart : {1.5, 3., 5., 6.5}) {
                Pair scene(game, EntityKind::cow, apart, 0, command);
                std::vector<double> seen;
                for (int i = 0; i < 6; ++i) {
                    const double now = scene.strict->entity(level, scene.other)->position.x - 40.5 - apart;
                    if (now > .001) seen.push_back(now);
                    scene.step();
                }
                require(seen.size() >= way.size(), "it is pushed");
                for (std::size_t i = 0; i < way.size(); ++i)
                    require(std::abs(seen[i] - way[i]) < .0002,
                            std::format("{} {} at {}: {:.4f} after push {}, recorded {:.4f}", game, command, apart, seen[i], i + 1, way[i]));
            }
}

CIRCUIT_TEST("a projectile hits a cow of scale sixteen where its box begins") {
    for (const auto game : games) {
        Pair scene(game, EntityKind::snowball, 12., 4., false);
        for (int i = 0; i < 5; ++i) scene.step();
        require(!scene.strict->entity(level, scene.other).has_value(), "the snowball ends 7.2 blocks from the middle");
    }
}
} // namespace
} // namespace circuit::test::species

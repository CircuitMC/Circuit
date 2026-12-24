// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"

namespace circuit::test::scene {
namespace {
void bird(Scene& h) {
    h.command("summon parrot 0.5 0 0.5 {Owner:[I;0,1,0,5],Variant:2}");
    const auto birds = h.engine->player(player)->shoulders.size();
    for (int i = 0; i < 400 && h.engine->player(player)->shoulders.size() == birds; ++i) h.tick();
    require(h.engine->player(player)->shoulders.size() == birds + 1 && h.bodies(EntityKind::parrot).empty(), "the parrot sits on a shoulder");
    for (int i = 0; i < 25; ++i) h.tick();
}

void drift(Scene& h, double y) {
    h.input(h.play("move_player_pos_rot").f64(.5).f64(y).f64(.5).f32(0).f32(0).u8(0).take());
}

CIRCUIT_TEST("a parrot leaves the shoulder of a player who falls while the world is frozen") {
    for (auto version : releases) for (bool second : {false, true}) {
        Scene h(version, 0);
        bird(h);
        if (second) bird(h);
        h.drain();
        const auto birds = h.engine->player(player)->shoulders.size();
        require(birds == (second ? 2u : 1u), "both shoulders");
        Frozen world(h);
        std::size_t born{};
        for (const double y : {.6, 1.2, .9, .5}) {
            drift(h, y);
            world.turn();
            born += h.look().born.size();
        }
        world.turn();
        born += h.look().born.size();
        require(born == birds, "each parrot appears once");
        world.thaw();
        require(h.engine->player(player)->shoulders.empty(), "none is left");
        for (int i = 0; i < 5; ++i) h.tick();
        const auto seen = h.look();
        require(seen.born.empty() && seen.gone.empty() && h.bodies(EntityKind::parrot).size() == birds,
                "the thaw neither repeats nor removes them");
    }
}

CIRCUIT_TEST("a parrot leaves the shoulder of a player who dies or falls while the world runs") {
    for (auto version : releases) for (bool death : {false, true}) {
        Scene h(version, 0);
        bird(h);
        h.drain();
        if (death) h.command("kill @s");
        for (const double y : {.6, 1.2, .9, .5}) {
            if (!death) drift(h, y);
            h.tick();
        }
        require(h.look().born.size() >= 1 && h.bodies(EntityKind::parrot).size() == 1, "one parrot");
    }
}
} // namespace
} // namespace circuit::test::scene

// SPDX-License-Identifier: AGPL-3.0-only
// Records that leave the world and come back, and records that are written
// back after something else changed in the same tick.
#include "saved_fixture.hpp"
#include "species_scene.hpp"
#include "../../src/gameplay/boat.hpp"
#include "../../src/gameplay/mount.hpp"
#include <circuit/gameplay/reward_loot.hpp>

namespace {
using namespace circuit::test;
using species::Scene;
using species::visitor;
namespace boats = circuit::gameplay::detail::boats;
namespace mounts = circuit::gameplay::detail::mounts;

const Entity& only(const WorldDump& state, EntityKind kind) {
    const auto& all = state.overworld().entities;
    require(std::ranges::count(all, kind, &Entity::kind) == 1, std::format("one {}", entity_kind_name(kind)));
    return *std::ranges::find(all, kind, &Entity::kind);
}

CIRCUIT_TEST("a parrot hit before it perches leaves the shoulder with a valid attacker") {
    for (auto game : species::games) {
        Scene s(game);
        auto state = s.with_player();
        const bool modern = s.bundle.protocol == 772;
        auto& bird = species::put(state, EntityKind::parrot, species::feet);
        bird.tick_count = 400;
        bird.mob().player_credit = 95;
        auto& pet = wildlife::as<wildlife::Parrot>(bird.mob().edit_equipped().profile);
        pet.owner = visitor;
        pet.perch_delay = 0;
        require(bird.set_animal_attacker({{3, 9}, 395, 395, 0, true, true, false, !modern}), "a hit five ticks ago");
        s.open(state);
        state = s.step();
        require(state.players.front().shoulder_mask && state.overworld().entities.empty(), "the bird perches");
        s.save(state);
        state.players.front().shoulder_delay = 0;
        state.players.front().shoulder_release = true;
        s.open(state);
        state = s.step();
        const auto& back = only(state, EntityKind::parrot);
        require(!state.players.front().shoulder_mask && back.tick_count <= 1 && back.animal_attacker().player == modern,
                "a new clock, and the attacker as after a reload");
        s.save(state);
        for (int i = 0; i < 110; ++i) state = s.step();
        s.save(state);
    }
}
} // namespace

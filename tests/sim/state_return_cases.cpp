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

CIRCUIT_TEST("a sweep that kills the rider of a ravager or a horse leaves no link on the mount") {
    for (auto game : species::games) for (bool raid : {true, false}) {
        const auto carrier = raid ? EntityKind::ravager : EntityKind::skeleton_horse;
        const auto rider = raid ? EntityKind::vindicator : EntityKind::skeleton;
        Scene s(game);
        s.with_player();
        auto state = s.step({SetPlayerSlot{visitor, 36, {items::diamond_sword, 1}}});
        state.players.front().avatar->on_ground = true;
        const auto mount = species::put(state, carrier, {56.5, 64., 10.5}, 4411, true).id;
        const auto actor = species::put(state, rider, {56.5, 64., 10.5}, 4412, true).id;
        auto& pair = state.level(species::level).entities;
        auto& hull = *std::ranges::find(pair, mount, &Entity::id);
        auto& top = *std::ranges::find(pair, actor, &Entity::id);
        hull.mob().edit_equipped().jockey = actor;
        top.position = mounts::jockey_seat(hull);
        (raid ? top.mob().health : top.skeleton().health) = 1.f;
        const auto before = hull.mob().health;
        require(boats::valid_links(state), "a seated rider");
        s.open(state);
        state = s.step({PlayerAttackAnimal{visitor, actor, 30}});
        const auto& hit = only(state, carrier);
        require(hit.mob().health < before && hit.mob().health > 0.f, "the sweep wounds the mount");
        require((raid ? only(state, rider).mob().health : only(state, rider).skeleton().health) == 0.f, "the rider dies");
        require(!hit.jockey().value, "nobody sits on the mount");
        require(boats::valid_links(state), "links that a save accepts");
        s.save(state);
        for (int i = 0; i < 25; ++i) state = s.step();
        s.save(state);
        // The column leaves and comes back with the mount in it.
        s.step({RemoveTicket{11}, PlayerPresence{visitor, species::feet, false}});
        for (int i = 0; i < 3; ++i) s.step();
        s.step({ticket(12, {3, 0}, 1)});
        for (int i = 0; i < 3; ++i) state = s.step();
        require(!only(state, carrier).returns && !only(state, carrier).jockey().value, "the mount is back alone");
        s.save(state);
    }
}

CIRCUIT_TEST("a wounded villager remembers the neighbor that the same sweep killed") {
    for (auto game : species::games) {
        Scene s(game);
        s.with_player();
        auto state = s.step({SetPlayerSlot{visitor, 36, {items::diamond_sword, 1}}});
        state.players.front().avatar->on_ground = true;
        const auto victim = species::put(state, EntityKind::villager, {56.5, 64., 10.}, 4411, true).id;
        const auto witness = species::put(state, EntityKind::villager, {57.3, 64., 10.}, 4412, true).id;
        std::ranges::find(state.level(species::level).entities, victim, &Entity::id)->mob().health = 1.f;
        s.open(state);
        state = s.step({PlayerAttackAnimal{visitor, victim, 30}});
        const auto& seen = *std::ranges::find(state.overworld().entities, witness, &Entity::id);
        require(seen.mob().health > 0.f && seen.mob().health < 20.f, "the sweep wounds the neighbor");
        const auto& talk = seen.resident().gossips;
        const auto told = [&](GossipType type) {
            return std::ranges::any_of(talk, [&](const auto& g) { return g.target == visitor && g.type == type; });
        };
        require(told(GossipType::major_negative) && told(GossipType::minor_negative), "the kill and the own wound");
        s.save(state);
    }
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

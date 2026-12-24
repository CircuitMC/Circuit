// SPDX-License-Identifier: AGPL-3.0-only
// A newborn entity passes over the UUID of every player that the state
// refers to at the start of the tick. The strict engine updates that set
// from the changes of each tick; the oracle collects it again.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <format>
#include <random>

namespace {
using namespace circuit::test;
namespace entity = circuit::entity;
constexpr auto surface = DimensionId::overworld;
constexpr entity::Uuid world_id{113, 27};

entity::Uuid first_choice(std::uint64_t id) {
    return entity::birth_identity(world_id, {id}, [](entity::Uuid) { return false; }).value().uuid;
}
PlayerKey rival(std::uint64_t id) {
    const auto uuid = first_choice(id);
    return {uuid.high, uuid.low};
}

CIRCUIT_TEST("newborn entities pass over exactly the players the last state referred to") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump state;
        state.entity_namespace = world_id;
        state.next_entity_id = 1;
        // Neither holder carries the map, so the first tick drops them. The
        // stored inventory keeps its player's reservation for good.
        state.last_map_id = 0;
        state.maps.emplace_back().holders = {{rival(1), 0}, {rival(2), 0}};
        state.players.emplace_back().player = rival(9);
        state.players.back().slots[9] = {1, 1};
        canonicalize(state);

        std::unique_ptr<circuit::runtime::Engine> strict, oracle;
        const auto open = [&] {
            strict = circuit::runtime::strict_engine_factory()(bundle, 5, {}, &state);
            oracle = circuit::oracle::oracle_engine_factory()(bundle, 5, {}, &state);
        };
        open();
        std::mt19937 random(9);
        Admissions admit;
        std::vector<PlayerKey> online;
        std::size_t taken = 0, passed = 0;
        for (int tick = 0; tick < 200; ++tick) {
            std::vector<CommandBody> bodies;
            if (!tick) append(bodies, {ticket(1, {0, 0}, 0), SetGameRule{"doMobSpawning", 0}});
            // Players whose UUID one of the next births would choose.
            if (random() % 2) {
                const auto key = rival(state.next_entity_id + random() % 4);
                bodies.push_back(PlayerPresence{key, {8, 80, 8}, true});
                if (std::ranges::find(online, key) == online.end()) online.push_back(key);
            }
            if (!online.empty() && random() % 2) {
                const auto at = online.begin() + static_cast<std::ptrdiff_t>(random() % online.size());
                bodies.push_back(PlayerPresence{*at, {8, 80, 8}, true, false});
                online.erase(at);
            }
            if (tick)
                for (auto n = random() % 3; n--;) bodies.push_back(SpawnItem{{8.5, 70, 8.5}, {}, {1, 1}, 32767, 0});
            const auto commands = admit(std::move(bodies));
            const auto from = state.next_entity_id;
            strict->advance(commands);
            oracle->advance(commands);
            state = strict->dump();
            require(state == oracle->dump(), "the same identities: " + first_difference(state, oracle->dump()));
            for (const auto& e : state.level(surface).entities)
                if (e.id.value >= from) ++(e.uuid == first_choice(e.id.value) ? taken : passed);
            if (tick % 60 == 59) open();
        }
        require(taken > 10 && passed > 10, "births meet free and reserved identities");
    }
}

// A trident, an arrow or a splash keeps its shooter's UUID after that mob is
// gone, and a stored profile keeps the last player who hit its owner.
CIRCUIT_TEST("newborn entities pass over exactly the shooters whose projectiles remain") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump state;
        state.entity_namespace = world_id;
        state.next_entity_id = 1;
        std::mt19937 random(31);
        std::uint64_t spare = 1u << 20;
        const auto arm = [&] {
            // Owners that the next births would choose, some of them twice.
            for (unsigned i = 0; i < 12; ++i) {
                // A UUID belongs to a mob or to a player, never to both.
                const bool shooter = i % 3 == 2 || i % 2;
                const auto owner = first_choice((state.next_entity_id / 2 + 9 + random() % 30) * 2 + shooter);
                Entity e(i % 3 == 0 ? EntityKind::trident : i % 3 == 1 ? EntityKind::arrow : EntityKind::splash);
                e.id = {state.next_entity_id++};
                e.uuid = first_choice(++spare);
                e.position = {8.5, 40. + random() % 200, 8.5};
                e.seeded = true;
                e.own_random = i;
                e.last_tick = state.time;
                if (e.kind == EntityKind::trident) {
                    e.trident().projectile = {circuit::gameplay::items::trident, 1};
                    if (shooter) e.trident().mob_owner = owner;
                    else e.trident().owner = {owner.high, owner.low};
                } else if (e.kind == EntityKind::arrow) {
                    auto& shot = e.arrow().shot.emplace();
                    shot.weapon = {circuit::gameplay::items::bow, 1};
                    shot.has_origin = true;
                    shot.pickup_disabled = shooter; // as every mob arrow
                    if (shooter) shot.set_mob_owner(owner);
                    else shot.owner = {owner.high, owner.low};
                } else {
                    auto& thrown = e.splash().thrown.emplace();
                    thrown.projectile = {circuit::gameplay::items::splash_potion, 1};
                    e.splash().set_mob_owner(owner);
                }
                state.level(surface).entities.push_back(std::move(e));
            }
            auto& p = state.players.emplace_back();
            p.player = {77, ++spare};
            p.slots[9] = {1, 1};
            const auto credit = first_choice((state.next_entity_id / 2 + 1 + random() % 30) * 2);
            p.avatar.emplace().position = {8.5, 80, 8.5};
            p.profile.contact = {{credit.high, credit.low}, {}, 0, 100};
            canonicalize(state);
        };

        std::unique_ptr<circuit::runtime::Engine> strict, oracle;
        const auto open = [&] {
            strict = circuit::runtime::strict_engine_factory()(bundle, 5, {}, &state);
            oracle = circuit::oracle::oracle_engine_factory()(bundle, 5, {}, &state);
        };
        open();
        Admissions admit;
        state = strict->dump();
        std::size_t taken = 0, passed = 0, removed = 0;
        for (int tick = 0; tick < 240; ++tick) {
            if (tick % 40 == 1) {
                arm();
                open();
            }
            std::vector<CommandBody> bodies;
            if (!tick) append(bodies, {ticket(1, {0, 0}, 0), SetGameRule{"doMobSpawning", 0}});
            if (tick % 40 == 20) bodies.push_back(RemoveTicket{1});
            if (tick % 40 == 28) bodies.push_back(ticket(1, {0, 0}, 0));
            const auto& there = state.level(surface).entities;
            if (tick % 40 < 20 && random() % 3 == 0 && !there.empty()) {
                bodies.push_back(RemoveEntity{there[random() % there.size()].id});
                ++removed;
            }
            if (tick % 40 > 1 && tick % 40 < 20)
                for (auto n = random() % 3; n--;) bodies.push_back(SpawnItem{{8.5, 70, 8.5}, {}, {1, 1}, 32767, 0});
            const auto commands = admit(std::move(bodies));
            const auto from = state.next_entity_id;
            strict->advance(commands);
            oracle->advance(commands);
            state = strict->dump();
            require(state == oracle->dump(), "the same identities: " + first_difference(state, oracle->dump()));
            for (const auto& e : state.level(surface).entities)
                if (e.id.value >= from && e.kind == EntityKind::item && !of_kind(strict->trace(), TraceKind::entity_spawned).empty())
                    ++(e.uuid == first_choice(e.id.value) ? taken : passed);
        }
        require(taken > 10 && passed > 10 && removed > 10, std::format("births {} free, {} reserved", taken, passed));
    }
}
} // namespace

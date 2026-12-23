// SPDX-License-Identifier: AGPL-3.0-only
// A newborn entity passes over the UUID of every player that the state
// refers to at the start of the tick. The strict engine updates that set
// from the changes of each tick; the oracle collects it again.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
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
} // namespace

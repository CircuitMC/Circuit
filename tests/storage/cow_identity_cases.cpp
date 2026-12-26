// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/entity/identity_index.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <array>
#include <cstdint>
#include <vector>

namespace {
using namespace circuit;
using test::require;

std::vector<entity::Uuid> candidates(entity::Uuid ns, std::uint64_t id) {
    std::vector<entity::Uuid> out;
    const auto result = entity::birth_identity(ns, {id}, [&](auto value) {
        out.push_back(value);
        return true;
    });
    require(!result && out.size() == 4, "all candidates occupied");
    return out;
}

CIRCUIT_TEST("birth preflight includes stored entities and players without consuming either identity") {
    gameplay::WorldDump world;
    constexpr entity::Uuid ns{57, 6000};
    world.entity_namespace = ns;
    world.next_entity_id = 4;
    const auto baby = candidates(ns, 4);
    const auto orb = candidates(ns, 5);
    for (std::size_t i = 0; i < 3; ++i) {
        auto& cold = world.level(contracts::DimensionId::the_nether).entities.emplace_back();
        cold.id = {i + 1};
        cold.uuid = orb[i];
    }
    entity::IdentityIndex index(world);
    index.begin(world);
    require(index.can_birth({4}, 2) && !index.entity_occupied(baby.front()) && !index.entity_occupied(orb.back()),
            "read-only success and fourth candidate available");
    require(index.admit(contracts::SetPlayerSlot{{orb.back().high, orb.back().low}, 36, {}}), "reserve final candidate");
    require(!index.can_birth({4}, 2) && index.can_birth({4}, 1) && !index.entity_occupied(baby.front()),
            "no partial reservation of the calf when the orb cannot spawn");
    index.begin(world);
    require(index.can_birth({4}, 2) && index.birth({4}) == baby.front() && index.birth({5}) == orb.back(),
            "the normal serial allocator produces both preflight identities");
}

CIRCUIT_TEST("birth preflight requires a representable next global ID for the entire batch") {
    gameplay::WorldDump world;
    world.entity_namespace = entity::Uuid{30, 1};
    world.next_entity_id = 1;
    const entity::IdentityIndex index(world);
    require(!index.can_birth({0}, 1) && !index.can_birth({1}, 0), "invalid request");
    require(index.can_birth({1}, 101) && index.can_birth({1}, 5000) && !index.can_birth({UINT64_MAX - 270}, 271),
            "the load of a full cart and a large kill command");
    require(index.can_birth({1}, 5) && index.can_birth({UINT64_MAX - 100}, 100) &&
            !index.can_birth({UINT64_MAX - 99}, 100), "preflight the last complete 100-stack grant");
    require(!index.can_birth({UINT64_MAX}, 1) && !index.can_birth({UINT64_MAX - 1}, 2), "exhaustion");
    require(index.can_birth({UINT64_MAX - 1}, 1) && index.can_birth({UINT64_MAX - 2}, 2), "last available IDs");
    require(index.can_birth({UINT64_MAX - 3}, 3) && !index.can_birth({UINT64_MAX - 2}, 3),
            "a third identity also needs room for the following counter");
    require(index.can_birth({UINT64_MAX - 4}, 4) && !index.can_birth({UINT64_MAX - 3}, 4),
            "an entire herd needs four identities and its successor");
}

CIRCUIT_TEST("a chick, orb and egg preflight sees all earlier reservations and does not consume a partial group") {
    constexpr entity::Uuid ns{56, 72};
    const auto chick = candidates(ns, 6);
    const auto orb = candidates(ns, 7);
    const auto egg = candidates(ns, 8);
    for (const auto* blocked : {&orb, &egg}) {
        gameplay::WorldDump world;
        world.entity_namespace = ns;
        world.next_entity_id = 6;
        auto& end = world.level(contracts::DimensionId::the_end);
        for (std::size_t i = 0; i < blocked->size(); ++i) {
            auto& cold = end.entities.emplace_back();
            cold.id = {i + 1};
            cold.uuid = (*blocked)[i];
            cold.returns = true;
        }
        const auto available = blocked == &egg ? 2U : 1U;
        const entity::IdentityIndex full(world);
        require(full.can_birth({6}, available) && !full.can_birth({6}, available + 1) &&
                !full.can_birth({6}, 3) && !full.entity_occupied(chick.front()), "cold entity collision");
        end.entities.pop_back();
        entity::IdentityIndex index(world);
        index.begin(world);
        require(index.can_birth({6}, 3) && !index.entity_occupied(blocked->back()), "fourth choice available");
        const auto last = blocked->back();
        require(index.admit(contracts::SetPlayerSlot{{last.high, last.low}, 36, {}}), "reserve final candidate");
        require(!index.can_birth({6}, 3) && !index.entity_occupied(chick.front()) &&
                !index.entity_occupied(orb.back()) && !index.entity_occupied(egg.back()),
                "a failed later allocation must not leak any identities");
        index.begin(world);
        require(index.can_birth({6}, 3) && index.birth({6}) == chick.front() &&
                index.birth({7}) == (blocked == &orb ? orb.back() : orb.front()) &&
                index.birth({8}) == (blocked == &egg ? egg.back() : egg.front()), "ordinary allocation agrees");
    }
}

CIRCUIT_TEST("a four-member herd is preflighted before any identity is assigned") {
    gameplay::WorldDump world;
    constexpr entity::Uuid ns{86, 74};
    world.entity_namespace = ns;
    world.next_entity_id = 6;
    const auto final = candidates(ns, 9);
    auto& cold = world.level(contracts::DimensionId::the_end).entities;
    for (std::size_t n = 0; n < final.size(); ++n) {
        auto& body = cold.emplace_back();
        body.id = {n + 1};
        body.uuid = final[n];
        body.returns = true;
    }
    const entity::IdentityIndex occupied(world);
    require(!occupied.can_birth({6}, 4) && occupied.can_birth({6}, 3), "last collision only");
    cold.pop_back();
    entity::IdentityIndex index(world);
    index.begin(world);
    require(index.can_birth({6}, 4), "the fourth member can take the last free candidate");
    const auto last = final.back();
    require(index.admit(contracts::SetPlayerSlot{{last.high, last.low}, 36, {}}), "player reservation");
    require(!index.can_birth({6}, 4) && index.can_birth({6}, 3), "player blocks only the final member");
    for (unsigned i = 6; i < 9; ++i)
        require(!index.entity_occupied(candidates(ns, i).front()), "no partial preflight");
    index.begin(world);
    require(index.can_birth({6}, 4), "check again without the player");
    for (unsigned i = 6; i < 9; ++i)
        require(index.birth({i}) == candidates(ns, i).front(), "ordinary assignment with no skipped ID");
    require(index.birth({9}) == last, "the fourth member receives the reserved candidate");
}
} // namespace

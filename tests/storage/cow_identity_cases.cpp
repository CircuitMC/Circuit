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
    require(!index.can_birth({0}, 1) && !index.can_birth({1}, 0) && !index.can_birth({1}, 3), "invalid request");
    require(!index.can_birth({UINT64_MAX}, 1) && !index.can_birth({UINT64_MAX - 1}, 2), "exhaustion");
    require(index.can_birth({UINT64_MAX - 1}, 1) && index.can_birth({UINT64_MAX - 2}, 2), "last available IDs");
}
} // namespace

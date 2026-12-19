// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/trace.hpp>
#include <array>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("spawn egg call identifies one complete adult appearance in a command") {
    using enum TraceKind;
    static_assert(static_cast<unsigned>(splash_extinguished) == 89 && static_cast<unsigned>(spawn_egg_sound) == 90);
    constexpr BlockPos at{5, 71, -2};
    std::array group{
        TraceRecord{{9, Phase::commands, 7, 1}, entity_spawned, at, 17},
        TraceRecord{{9, Phase::commands, 7, 2}, entity_spawn_position, at},
        TraceRecord{{9, Phase::commands, 7, 3}, entity_spawn_velocity, at},
        TraceRecord{{9, Phase::commands, 7, 4}, spawn_egg_sound, at, 17, 13, 21},
    };
    require(spawn_egg_call(group) && describe(group.back()).find("spawn_egg_sound") != std::string::npos &&
            !spawn_egg_call(std::span{group}.first(3)), "complete ordered appearance");
    const auto rejects = [&](auto change) {
        auto copy = group;
        change(copy);
        return !spawn_egg_call(copy);
    };
    require(rejects([](auto& r) { r[0].kind = entity_loaded; }) &&
            rejects([](auto& r) { r[1].key.root++; }) && rejects([](auto& r) { r[2].key.seq++; }) &&
            rejects([](auto& r) { r[3].dimension = DimensionId::the_nether; }) &&
            rejects([](auto& r) { r[1].pos.x++; }) && rejects([](auto& r) { r[3].a++; }) &&
            rejects([](auto& r) { r[3].a = r[0].a = 0; }),
            "reject unrelated positions, commands, dimensions, IDs and restored entities");
}

CIRCUIT_TEST("spawn egg child feedback requires a complete birth and a valid user hand") {
    using enum TraceKind;
    static_assert(static_cast<unsigned>(spawn_egg_child) == 91);
    std::array group{
        TraceRecord{{4, Phase::commands, 2, 0}, entity_spawned, {}, 99},
        TraceRecord{{4, Phase::commands, 2, 1}, entity_spawn_position, {}},
        TraceRecord{{4, Phase::commands, 2, 2}, entity_spawn_velocity, {}},
        TraceRecord{{4, Phase::commands, 2, 3}, spawn_egg_child, {}, 0, 7, 11},
    };
    require(describe(group.back()).find("spawn_egg_child") != std::string::npos, "readable child trace");
    for (auto hand : {0ULL, 1ULL, 2ULL, 256ULL, ~0ULL}) {
        group.back().a = hand;
        require(spawn_egg_appearance(group) == (hand < 2) && !spawn_egg_call(group),
                "hand is exact and a child does not call");
    }
    group.back().a = 1;
    for (int n = 0; n < 4; ++n)
        require(!spawn_egg_appearance(std::span{group}.first(n)), "no partial cue");
    group.front().a = UINT64_MAX;
    require(!spawn_egg_appearance(group), "invalid entity ID");
    group.front().a = 99;
    group.back().b = group.back().c = 0;
    require(!spawn_egg_appearance(group), "missing player");
    group.back().c = 1;
    group[1].key.tick++;
    require(!spawn_egg_appearance(group), "a motion from a different tick cannot complete a birth");
}
} // namespace

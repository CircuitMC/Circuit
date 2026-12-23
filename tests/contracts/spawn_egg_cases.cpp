// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/trident_launch.hpp>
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
CIRCUIT_TEST("hostile spawn eggs reserve the playerless appearance for one dispenser block tick") {
    using enum TraceKind;
    const BlockPos at{-1, 64, 0};
    const std::array group{
        TraceRecord{{5, Phase::block_ticks, 4, 0}, entity_spawned, at, 19},
        TraceRecord{{5, Phase::block_ticks, 4, 1}, entity_spawn_position, at},
        TraceRecord{{5, Phase::block_ticks, 4, 2}, entity_spawn_velocity, at},
        TraceRecord{{5, Phase::block_ticks, 4, 3}, spawn_egg_sound, at, 19},
    };
    require(spawn_egg_call(group), "complete scheduled placement");
    const auto rejects = [&](auto change) {
        auto copy = group;
        change(copy);
        return !spawn_egg_appearance(copy);
    };
    require(rejects([](auto& r) { r[3].b = 7; }) && rejects([](auto& r) { r[3].c = 7; }) &&
            rejects([](auto& r) { r[3].kind = spawn_egg_child; r[3].a = 0; }) &&
            rejects([](auto& r) { for (auto& e : r) e.key.phase = Phase::commands; }) &&
            rejects([](auto& r) { for (auto& e : r) e.key.phase = Phase::entities; }) &&
            rejects([](auto& r) { r[1].key.phase = Phase::commands; }) &&
            rejects([](auto& r) { r[1].dimension = DimensionId::the_end; }) &&
            rejects([](auto& r) { ++r[2].pos.y; }) &&
            rejects([](auto& r) { ++r[2].key.root; }) &&
            rejects([](auto& r) { ++r[3].key.seq; }) &&
            rejects([](auto& r) { for (auto& e : r) --e.key.seq; }),
            "no foreign players, hand variants, phases, positions or nonconsecutive records");
}

CIRCUIT_TEST("hostile spawn eggs silent drowned keep a single unambiguous trident launch boundary") {
    using enum TraceKind;
    const BlockPos pos{2, -58, 9};
    constexpr std::uint64_t spear = 21;
    const auto y = std::uint64_t{std::bit_cast<std::uint32_t>(std::int32_t{-480})} << 32;
    const std::array group{
        TraceRecord{{5, Phase::entities, 4, 0}, entity_spawned, pos, 19, 0, spear},
        TraceRecord{{5, Phase::entities, 4, 1}, entity_spawn_position, pos},
        TraceRecord{{5, Phase::entities, 4, 2}, entity_spawn_velocity, pos},
        TraceRecord{{5, Phase::entities, 4, 3}, trident_throw_sound, {2, -60, 9}, 19, 0, y},
    };
    auto normal = group;
    normal[3].c |= std::bit_cast<std::uint32_t>(1.f);
    require(trident_cue(group, spear) == TridentCue::silent && trident_cue(normal, spear) == TridentCue::normal,
            "pitch occupies the low word and the drowned speaks at its feet");
    for (auto& event : normal) event.key.phase = Phase::commands;
    require(trident_cue(normal, spear) == TridentCue::normal, "player launches keep the ordinary cue");
    const auto rejects = [&](auto edit) {
        auto candidate = group;
        edit(candidate);
        return !trident_cue(candidate, spear);
    };
    require(rejects([](auto& r) { r[3].c |= 0x80000000U; }) &&
            rejects([](auto& r) { r[3].c |= 0x7f800000U; }) &&
            rejects([](auto& r) { for (auto& e : r) e.key.phase = Phase::commands; }) &&
            rejects([](auto& r) { for (auto& e : r) e.key.phase = Phase::block_ticks; }) &&
            rejects([](auto& r) { for (auto& e : r) e.key.root = 0; }) &&
            rejects([](auto& r) { ++r[3].a; }) &&
            rejects([](auto& r) { ++r[1].pos.y; }) &&
            rejects([](auto& r) { r[2].kind = entity_spawn_position; }) &&
            rejects([](auto& r) { r[1].dimension = DimensionId::the_end; }) &&
            rejects([](auto& r) { for (auto& e : r) --e.key.seq; }) && !trident_cue(group, 3),
            "negative zero, infinity, foreign or disconnected births never suppress a cue");
}
} // namespace

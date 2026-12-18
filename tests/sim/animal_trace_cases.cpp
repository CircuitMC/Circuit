// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/runtime/engine.hpp>
#include <array>
#include <vector>

using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("visible events and command prefixes keep love feedback in order without adding touches") {
    const TraceRecord start{{4, Phase::commands, 3, 0}, TraceKind::command_applied, {}, 17};
    const TraceRecord love{{4, Phase::commands, 3, 1}, TraceKind::animal_love_started, {-2, -60, 3}, 8};
    const TraceRecord slot{{4, Phase::commands, 3, 2}, TraceKind::player_slot_changed, {}, 1, 2, 36ULL << 48};
    const TraceRecord hidden{{4, Phase::commands, 4, 0}, TraceKind::level_random_draw, {}};
    const std::array trace{start, love, slot, hidden};
    const std::vector expected{start, love, slot};
    require(circuit::runtime::visible_events(trace) == expected, "only the random draw is private");
    const auto prefix = circuit::runtime::capture_command_prefix(4, 3, trace, {});
    require(prefix.events == expected && prefix.slots.size() == 1 && prefix.slots.front().slot == 36,
            "the event precedes the single changed slot");
    const auto alone = circuit::runtime::capture_command_prefix(4, 3, std::array{start, love}, {});
    require(alone.events == std::vector{start, love} && alone.slots.empty(), "feedback needs no slot change");
}

CIRCUIT_TEST("birth feedback shares the acting root and is visible before the new entity") {
    const TraceRecord hidden{{8, Phase::entities, 19, 0}, TraceKind::level_random_draw, {}};
    const TraceRecord birth{{8, Phase::entities, 19, 1}, TraceKind::animal_bred, {-2, -60, 3}, 19, 42, 17};
    const TraceRecord child{{8, Phase::entities, 19, 2}, TraceKind::entity_spawned, birth.pos, 42};
    const std::array trace{hidden, birth, child};
    require(circuit::runtime::visible_events(trace) == std::vector{birth, child},
            "project the parent before announcing the newborn");
}

CIRCUIT_TEST("injury is visible on the damage turn before the animal disappears") {
    const TraceRecord hit{{1, Phase::entities, 5, 0}, TraceKind::animal_void_hurt, {2, -129, 3}, 5, 0, 4};
    require(circuit::runtime::visible_events(std::array{hit}) == std::vector{hit}, "a hit needs no removal");
}

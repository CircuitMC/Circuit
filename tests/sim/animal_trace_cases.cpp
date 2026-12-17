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

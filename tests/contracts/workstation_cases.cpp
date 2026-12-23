// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/workstation.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("workstation records separate fixed cues from an enchanting pitch") {
    static_assert(static_cast<unsigned>(TraceKind::workstation_use) == 150);
    using enum WorkstationUse;
    TraceRecord e{{91, Phase::commands, 4, 2}, TraceKind::workstation_use, {5, -60, -9}, 7, 11, 0};
    for (const auto action : {cut, weave, map, smith, grind, forge, break_anvil}) {
        const WorkstationEvent expected{action};
        e.c = expected.payload();
        require(workstation_data(e) == expected && describe(e).find("workstation_use") != std::string::npos, "fixed");
        for (int bit = 8; bit < 64; ++bit) {
            e.c = expected.payload() | (1ULL << bit);
            require(!workstation_data(e), "extra bits on a fixed event");
        }
    }
    for (const auto pitch : {.9f, .9433629f, .95735675f, 1.f}) {
        const WorkstationEvent expected{enchant, pitch};
        e.c = expected.payload();
        require(workstation_data(e) == expected, "preserve pitch");
        e.c |= 1ULL << 31;
        require(!workstation_data(e), "reserved bits");
    }
    for (const auto pitch : {0.f, -1.f, .89f, 1.01f, std::numeric_limits<float>::infinity(),
                             std::numeric_limits<float>::quiet_NaN()}) {
        e.c = WorkstationEvent{enchant, pitch}.payload();
        require(!workstation_data(e), "invalid enchanting pitch");
    }
    for (std::uint64_t code : {0, 8, 9, 255}) {
        e.c = code;
        require(!workstation_data(e), "absent pitch or unknown action");
    }
    e.c = WorkstationEvent{smith}.payload();
    e.key.phase = Phase::entities;
    require(!workstation_data(e), "non-command source");
    e.key.phase = Phase::commands;
    e.kind = TraceKind::recipe_used;
    require(!workstation_data(e), "unrelated record");
}
} // namespace

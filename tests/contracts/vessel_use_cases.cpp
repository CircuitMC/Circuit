// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/vessel_use.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("cauldron and mud events encode both hands and exclude other actions") {
    static_assert(static_cast<unsigned>(TraceKind::vessel_use) == 85);
    using enum VesselUse;
    for (const auto action : {fill_bottle, empty_bottle, take_water, take_lava, take_snow, pour_water, pour_lava,
                              pour_snow, mud, wash_dye, wash_banner, wash_box}) {
        for (std::uint8_t slot = hotbar_first; slot <= offhand_slot; ++slot) {
            const VesselUseEvent event{action, slot};
            TraceRecord record{{17, Phase::commands, 2, 3}, TraceKind::vessel_use, {-1, 60, -7}, 11, 42, event.payload()};
            require(vessel_use_data(record) == event && describe(record).find("vessel_use") != std::string::npos, "encode");
            record.c |= std::uint64_t{1} << 16;
            require(!vessel_use_data(record), "reserved bit");
            record.c = event.payload();
            record.kind = TraceKind::tool_use;
            require(!vessel_use_data(record), "unrelated event");
        }
    }
    for (const auto payload : {0x2400, 0x240d, 0x2301, 0x2e01}) {
        TraceRecord record{};
        record.kind = TraceKind::vessel_use;
        record.c = payload;
        require(!vessel_use_data(record), "action or hand out of range");
    }
}
} // namespace

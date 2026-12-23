// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/container_use.hpp>
#include <limits>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("source and hive events preserve both hands and signed sound coordinates across movement") {
    static_assert(static_cast<unsigned>(TraceKind::container_use) == 86);
    using enum ContainerUse;
    constexpr BlockPos cell{2, -60, -4};
    for (auto action : {bottle_water, bottle_honey, bottle_breath, shear_hive, take_water, take_lava, take_snow,
                        pour_water, pour_lava, place_snow, evaporate}) {
        for (std::uint8_t slot = hotbar_first; slot <= offhand_slot; ++slot) {
            const ContainerUseEvent event{action, slot, {-.342247, -59.127, .3825}};
            TraceRecord e{{1, Phase::commands, 3, 7}, TraceKind::container_use, cell, 5, 7, event.payload(cell).value()};
            const auto use = container_use_data(e);
            require(use && use->slot == slot && use->action == action && !use->broken &&
                    describe(e).find("container_use") != std::string::npos, "event and hand");
            const auto eighths = [](double x) { return static_cast<int>(x * 8); };
            require(eighths(use->at.x) == -2 && eighths(use->at.y) == -473 && eighths(use->at.z) == 3,
                    "coordinates truncate toward zero");
            e.c |= 128;
            require(container_use_data(e).has_value() == (action == shear_hive), "only the shears can break");
            e.kind = TraceKind::vessel_use;
            require(!container_use_data(e), "unrelated payload");
        }
    }
    ContainerUseEvent invalid{bottle_water, hotbar_first, {10, -60, -4}};
    require(!invalid.payload(cell), "no wrapped offsets");
    invalid.at.x = std::numeric_limits<double>::infinity();
    require(!invalid.payload(cell), "no infinite origin");
    invalid.at.x = -6;
    require(invalid.payload(cell).has_value(), "negative limit");
    invalid.slot = 35;
    require(!invalid.payload(cell), "neither hand");
}
} // namespace

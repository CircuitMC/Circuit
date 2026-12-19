// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/cake_use.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("cake use records placement, extinguishing and main-hand bites without spare bits") {
    static_assert(static_cast<unsigned>(TraceKind::cake_use) == 93);
    using enum CakeUse;
    for (auto action : {place_cake, place_candle, add_candle, extinguish, bite}) {
        for (std::uint8_t slot = hotbar_first; slot <= offhand_slot; ++slot) {
            const CakeUseEvent value{action, slot};
            TraceRecord event{{23, Phase::commands, 1, 4}, TraceKind::cake_use, {-2, 64, 9}, 1, 2, value.payload()};
            if (slot == offhand_slot && action == bite) require(!cake_use_data(event), "only the main hand eats");
            else require(cake_use_data(event) == value && describe(event).find("cake_use") != std::string::npos,
                         "the affected cell and actual hand identify this cake action");
            event.c |= 1ull << 16;
            require(!cake_use_data(event), "unknown extra fields");
            event.c = value.payload();
            event.kind = TraceKind::block_changed;
            require(!cake_use_data(event), "wrong event");
        }
    }
    for (auto invalid : {0, 1, 0x2302, 0x2e01, 0x2400, 0x2406}) {
        TraceRecord event{};
        event.kind = TraceKind::cake_use;
        event.c = invalid;
        require(!cake_use_data(event), "unknown operation or slot");
    }
}
} // namespace

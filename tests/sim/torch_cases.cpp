// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include "../support/saved_ticks.hpp"

namespace {
using namespace circuit::test;

CIRCUIT_TEST("a torch remembers the first turn-off at age sixty and the burnout deadline across restarts") {
    // The lever at (0,2,6) in torch_basics on both releases. The first
    // seven pulses are too short for the lamp to go dark.
    constexpr BlockPos lever{0, 2, 6}, torch{1, 1, 6}, lamp{2, 1, 6};
    constexpr int uses[]{20, 23, 28, 31, 36, 39, 44, 47, 52, 55, 60, 63, 68, 71, 80, 83};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        dispenser::Rack rack(game, DimensionId::overworld);
        rack.step({place({0, 1, 6}, blocks::stone()), place(lever, blocks::lever()), place(lamp, blocks::lamp())});
        rack.step({place(torch, blocks::wall_torch(Direction::east))});
        for (int tick = 20; tick <= 241; ++tick) {
            const auto state = std::ranges::contains(uses, tick) ? rack.step({use_lever(lever)}) : rack.step();
            if (tick == 80 || tick == 81)
                require(state.overworld().turn_offs.size() == (tick == 80 ? 7U : 8U), "inclusive burnout window");
            if (tick >= 80)
                require(state_at(state, torch) == blocks::wall_torch(Direction::east, tick == 80 || tick == 241),
                        "torch goes out at 81 and relights at 241");
            require(state_at(state, lamp) == blocks::lamp(tick < 85 || tick == 241), "lamp off from 85 through 240");
            if (tick == 80 || tick == 85 || tick == 240) {
                const auto& b = rack.bundle;
                rack.open(round_trip({std::string(b.id), std::string(b.rules->id), 23, state, {}}).state);
            }
        }
    }
}
} // namespace

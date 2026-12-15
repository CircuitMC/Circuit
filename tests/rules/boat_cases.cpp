// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/version.hpp>
#include <format>
#include <utility>
#include <vector>

namespace {
using namespace circuit::test;

// Isolate the vertical motion of e1 from boat_motion in a still pool.
// The initial fall, reversal and final drift agree on both versions.
void check_buoyancy(const char* id) {
    circuit::oracle::Oracle world(**BundleRegistry::select_for_simulation(id), 7);
    Admissions admit;
    world.advance(admit({ticket(1, {}, 1), SetGameRule{"randomTickSpeed", 0}}));
    std::vector<CommandBody> pool;
    for (int x = 0; x < 7; ++x)
        for (int z = 0; z < 7; ++z) {
            pool.push_back(place({x, 0, z}, blocks::stone()));
            const bool edge = x == 0 || z == 0 || x == 6 || z == 6;
            pool.push_back(place({x, 1, z}, edge ? blocks::stone() : blocks::water_source()));
        }
    pool.push_back(SummonEntity{"minecraft:oak_boat", {3.5, 2.0, 3.5}, {}, 80, 0});
    world.advance(admit(std::move(pool)));
    const auto sample = [&](Tick t, double height, double speed) {
        while (world.time() < t) world.advance({});
        const auto state = world.dump();
        const auto& boats = state.overworld().entities;
        require(boats.size() == 1 && boats.front().kind == EntityKind::boat, "one boat afloat");
        require(boats.front().position.y == height,
                std::format("tick {} boat height {}, expected {}", t, boats.front().position.y, height));
        require(boats.front().velocity.y == speed,
                std::format("tick {} boat vertical velocity {}, expected {}", t, boats.front().velocity.y, speed));
    };
    sample(7, 1.532624307997523, -0.0025403644571704454);
    sample(16, 1.5204465116793866, 1.2671061128816281e-4);
    sample(110, 1.5232638322213845, 7.785667527349105e-10);
}

CIRCUIT_TEST("boat buoyancy retains the exact vertical speed on 1.21.4") { check_buoyancy("java-1.21.4"); }
CIRCUIT_TEST("boat buoyancy retains the exact vertical speed on 1.21.8") { check_buoyancy("java-1.21.8"); }
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <bit>
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/gameplay/fireball_direction.hpp>
#include <cmath>

namespace {
using namespace circuit::contracts;
using circuit::test::require;

CIRCUIT_TEST("large fireball deflection keeps the original attacker's view direction") {
    using enum TraceKind;
    const TraceRecord swing{{10, Phase::commands, 2, 3}, player_attack, {}, 3, 4, 2};
    const auto angles = (std::uint64_t{std::bit_cast<std::uint32_t>(17.f)} << 32) |
                        std::bit_cast<std::uint32_t>(-22.f);
    const TraceRecord event{{10, Phase::commands, 2, 4}, fireball_deflected, {}, 80, angles, 1};
    require(fireball_event::deflected(swing, event), "one source");
    const auto v = circuit::gameplay::fireball_direction(fireball_event::yaw(event), fireball_event::pitch(event));
    require(std::abs(v.x + .2710331382824974) < 1.e-12 && std::abs(v.y - .3745408036203365) < 1.e-12 &&
            std::abs(v.z - .8867131578905171) < 1.e-12, "observed unit direction");
    auto bad = event;
    ++bad.key.seq;
    require(!fireball_event::deflected(swing, bad), "intervening operation");
    bad = event;
    bad.c = 2;
    require(!fireball_event::deflected(swing, bad), "reserved flag");
    bad = event;
    bad.b = 0x7f80000000000000ULL;
    require(!fireball_event::deflected(swing, bad), "infinite yaw");
    bad.b = std::bit_cast<std::uint32_t>(91.f);
    require(!fireball_event::deflected(swing, bad), "pitch out of bounds");
}

} // namespace

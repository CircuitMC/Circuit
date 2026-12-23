// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/scenario.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/catalyst.hpp>
#include <circuit/protocol/framing.hpp>
#include <bit>
#include <limits>

namespace circuit::test {
namespace {
CIRCUIT_TEST("catalyst bloom, spreading sound and charge packet use distinct coordinates and thresholds") {
    constexpr BlockPos at{0,-60,2};
    for (int version : {769,772}) {
        server::Wire wire(version);
        const auto sound = [&](int id, float volume, float pitch) {
            return protocol::Writer{}.varint(version == 769 ? 0x6f : 0x6e).varint(id).varint(4)
                .i32(4).i32(-476).i32(20).f32(volume).f32(pitch).i64(7).take();
        };
        require(wire.sculk_souls(at) == protocol::Writer{}.varint(version == 769 ? 0x2a : 0x29)
                    .boolean(false).boolean(false).f64(.5).f64(-58.85).f64(2.5)
                    .f32(.2f).f32(0).f32(.2f).f32(0).i32(2).varint(version == 769 ? 35 : 36).take(),
                "two souls 1.15 blocks over the base");
        TraceRecord bloom{{.phase = Phase::commands}, TraceKind::catalyst_bloom, at,
                          std::bit_cast<std::uint32_t>(.875f)};
        TraceRecord spread{{.phase = Phase::block_entities}, TraceKind::sculk_spread, at};
        TraceRecord charge{spread.key, TraceKind::sculk_charge, at, 0, 0};
        require(wire.catalyst_effect(bloom, 7) == sound(version == 769 ? 1229 : 1269, 2.f, .875f), "bloom");
        require(wire.catalyst_effect(spread, 7) == sound(version == 769 ? 1222 : 1262, 1.f, 1.f), "spread");
        for (auto n : {0,1,8,9,98,99,991,992,1000,1500}) {
            charge.a = n;
            charge.b = n != 0;
            int data = n == 0 ? 0 : n < 9 ? 65 : n < 99 ? 129 : n < 992 ? 193 : 257;
            require(wire.catalyst_effect(charge, 0) == wire.level_event(3006, {0,-60,2}, data), "charge intensity");
        }
        const auto bad = [&](TraceRecord e) {
            try { (void)wire.catalyst_effect(e, 0); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        spread.key.phase = Phase::commands;
        bloom.a |= 1ULL << 32;
        charge.a = 32001;
        require(bad(spread) && bad(bloom) && bad(charge), "phase, redundant bits and cursor ceiling");
        charge.a = 0;
        require(bad(charge), "no active faces in a clear");
        charge.a = 1;
        charge.b = 64;
        require(bad(charge), "no seventh face");
    }
}
} // namespace
} // namespace circuit::test

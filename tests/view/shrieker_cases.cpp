// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/scenario.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/vibration.hpp>
#include <circuit/protocol/framing.hpp>
#include <bit>
#include <limits>

namespace circuit::test {
namespace {
CIRCUIT_TEST("shrieker particles and all four warning holders retain their source coordinates") {
    constexpr BlockPos to{4, -60, 2};
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto type = registry::find_block(version == 769 ? "1.21.4" : "1.21.8", "sculk_shrieker").value();
        auto block = BlockState::registered(registry::block(type).default_state);
        TraceRecord source{{.phase = Phase::block_entities}, TraceKind::vibration_source, to,
                           double_bits(.5), double_bits(-59.5), double_bits(2.5)};
        TraceRecord route{source.key, TraceKind::vibration_travel, to, block.raw(), 4, 0};
        ++route.key.seq;
        require(wire.vibration(source, route) == protocol::Writer{}.varint(version == 769 ? 0x2a : 0x29)
            .boolean(false).boolean(false).f64(.5).f64(-59.5).f64(2.5).f32(0).f32(0).f32(0).f32(0)
            .i32(1).varint(version == 769 ? 46 : 47).varint(0).position({4,-60,2}).varint(4).take(),
            "block destination, four ticks");
        const auto bad = [&](auto a, auto b) {
            try { (void)wire.vibration(a, b); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        auto wrong = route;
        ++wrong.key.seq;
        require(bad(source, wrong), "unrelated pair");
        wrong = route;
        wrong.dimension = DimensionId::the_end;
        require(bad(source, wrong), "mixed dimensions");
        wrong = source;
        wrong.a = double_bits(std::numeric_limits<double>::infinity());
        require(bad(wrong, route), "nonfinite origin");
        wrong = route;
        wrong.b = 9;
        require(bad(source, wrong), "outside ordinary radius");
        wrong = route;
        wrong.c = 1;
        require(bad(source, wrong), "ordinary vibrations cannot route into a shrieker");
        const auto rejected = [&](TraceRecord e) {
            try { (void)wire.sensor_sound(e, 33); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        TraceRecord warning{{.phase = Phase::block_ticks}, TraceKind::shrieker_warning, to};
        for (unsigned n : {1, 2, 3, 4}) {
            warning.a = n;
            const int cue = (version == 769 ? 1545 : 1586) + static_cast<int>(n % 4);
            require(wire.sensor_sound(warning, 33) == protocol::Writer{}.varint(version == 769 ? 0x6f : 0x6e)
                    .varint(cue).varint(5).i32(32).i32(-480).i32(16).f32(5.f).f32(1.f).i64(33).take(),
                    "hostile sound at an integer offset with volume five");
        }
        warning.pos.x = -world_border - 10;
        require(!rejected(warning), "legal offset beyond world border");
        --warning.pos.x;
        require(rejected(warning), "offset outside range");
        warning.pos = to;
        warning.a = 0;
        require(rejected(warning), "no warning for level zero");
        warning.a = 5;
        require(rejected(warning), "unknown level");
        warning.a = 2;
        ++warning.b;
        require(rejected(warning), "no payload for pitch");
    }
}
} // namespace
} // namespace circuit::test

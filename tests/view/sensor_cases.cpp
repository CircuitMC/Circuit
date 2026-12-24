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
CIRCUIT_TEST("sensor packets preserve travel endpoints, block source and the observed pitches") {
    constexpr BlockPos to{4, -60, 2};
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto type = registry::find_block(version == 769 ? "1.21.4" : "1.21.8", "sculk_sensor").value();
        auto block = BlockState::registered(registry::block(type).default_state);
        TraceRecord source{{.phase = Phase::block_entities}, TraceKind::vibration_source, to,
                           double_bits(.5), double_bits(-59.5), double_bits(2.5)};
        TraceRecord route{source.key, TraceKind::vibration_travel, to, block.raw(), 4, 10};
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
        auto props = registry::properties(block.registry_state());
        for (auto& [key, value] : props) {
            if (key == "sculk_sensor_phase") value = "active";
            if (key == "power") value = "8";
        }
        auto active = BlockState::registered(registry::state_of(*registry::block_of(block.registry_state()), props).value());
        const auto pitch = version == 769 ? 0x3f780c3cU : 0x3f7d9e88U;
        TraceRecord on{source.key, TraceKind::sensor_click, to, active.raw(), pitch, 1};
        require(wire.sensor_sound(on, 71) == protocol::Writer{}.varint(version == 769 ? 0x6f : 0x6e)
            .varint(version == 769 ? 1235 : 1275).varint(4).i32(36).i32(-476).i32(20)
            .f32(1.f).f32(std::bit_cast<float>(pitch)).i64(71).take(), "start cue at the listener center");
        on.a = block.raw();
        bool rejected{};
        try { (void)wire.sensor_sound(on, 71); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "wrong phase for activation");
    }
}
} // namespace
} // namespace circuit::test

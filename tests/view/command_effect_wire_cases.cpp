// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../../src/view/effect_options.hpp"
#include "../support/check.hpp"
#include <limits>
#include <stdexcept>

namespace circuit::test {
namespace {
CIRCUIT_TEST("command sounds use direct holders and support independent stop filters") {
    using namespace protocol;
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto sound = version == 769 ? 0x6f : 0x6e;
        const auto stop = sound + 2;
        constexpr auto name = "lab:signal/key";
        auto expected = Writer().varint(sound).varint(0).string(name).boolean(false).varint(4)
            .i32(-1).i32(-487).i32(9).f32(0.5f).f32(2).i64(99).take();
        require(wire.play_named_sound(name, 4, {-0.21, -60.9, 1.2}, 0.5f, 2, 99) == expected, "fixed-point truncation");
        require(wire.stop_sound({}) == Writer().varint(stop).u8(0).take() &&
                wire.stop_sound(0) == Writer().varint(stop).u8(1).varint(0).take() &&
                wire.stop_sound({}, name) == Writer().varint(stop).u8(2).string(name).take() &&
                wire.stop_sound(2, name) == Writer().varint(stop).u8(3).varint(2).string(name).take(),
                "all four stop combinations");
        const auto rejects = [](auto emit) {
            try { emit(); } catch (const std::invalid_argument&) { return true; }
            return false;
        };
        require(rejects([&] { wire.play_named_sound("Upper", 0, {}, 1, 1, 1); }) &&
                rejects([&] { wire.stop_sound(11); }) && rejects([&] { wire.stop_sound(10); }) == (version == 769) &&
                rejects([&] { wire.play_named_sound(name, 0, {}, -1, 1, 1); }) &&
                rejects([&] { wire.play_named_sound(name, 0, {}, 1, 3, 1); }) &&
                rejects([&] { wire.play_named_sound(name, 0, {std::numeric_limits<double>::infinity()}, 1, 1, 1); }),
                "invalid source, name, position and levels");
    }
}
CIRCUIT_TEST("simple particles have a versioned bare ID and two independent visibility bits") {
    using namespace protocol;
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        using server::effect_data::particle;
        require(!particle(version, "minecraft:block") && !particle(version, "minecraft:dust") &&
                !particle(version, "other:flame") && particle(version, "minecraft:flame") == 31 &&
                particle(version, "minecraft:firefly").has_value() == (version == 772),
                "the lookup excludes missing types and particles requiring additional data");
        const auto expected = Writer().varint(version == 769 ? 0x2a : 0x29).boolean(true).boolean(false)
            .f64(8.5).f64(-60).f64(6.5).f32(1).f32(2).f32(3).f32(0.75f).i32(10)
            .varint(version == 769 ? 63 : 64).take();
        require(wire.simple_particle("minecraft:sweep_attack", {8.5, -60, 6.5}, {1, 2, 3}, .75f, 10, true) == expected,
                "force increases viewing distance without overriding particle settings");
        bool invalid{};
        try { wire.simple_particle("minecraft:item", {}, {}, 0, 1, false); }
        catch (const std::invalid_argument&) { invalid = true; }
        require(invalid, "no incomplete wire payload for a parameterized particle");
    }
}
} // namespace
} // namespace circuit::test

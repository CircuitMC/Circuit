// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <span>

namespace circuit::test {
namespace {
using contracts::SoundEvent;

CIRCUIT_TEST("fire charge use reproduces both observed block sound packets") {
    // Both clients received these bytes for the same target cell. The
    // encoder receives the sampled pitch and seed as inputs.
    const auto check = [](int version, std::uint32_t pitch, std::int64_t seed,
                          const std::array<std::uint8_t, 32>& expected) {
        const server::Wire wire(version);
        const auto bytes = wire.sound(SoundEvent::fire_charge_use, {-12, -59, 4}, std::bit_cast<float>(pitch), seed);
        require(std::ranges::equal(bytes, std::as_bytes(std::span{expected})), "observed fire charge sound bytes");
    };
    check(769, 0x3f8ed057, 5604132155887833822LL, {
        0x6f, 0x93, 0x04, 0x04, 0xff, 0xff, 0xff, 0xa4, 0xff, 0xff, 0xfe, 0x2c, 0x00, 0x00, 0x00, 0x24,
        0x3f, 0x80, 0x00, 0x00, 0x3f, 0x8e, 0xd0, 0x57, 0x4d, 0xc5, 0xe0, 0x80, 0xfa, 0x09, 0xd2, 0xde});
    check(772, 0x3f8a12f2, -8723146945311777594LL, {
        0x6e, 0x9f, 0x04, 0x04, 0xff, 0xff, 0xff, 0xa4, 0xff, 0xff, 0xfe, 0x2c, 0x00, 0x00, 0x00, 0x24,
        0x3f, 0x80, 0x00, 0x00, 0x3f, 0x8a, 0x12, 0xf2, 0x86, 0xf1, 0x28, 0x12, 0x09, 0x28, 0x5c, 0xc6});
}

CIRCUIT_TEST("block sound appends keep trace ordinals distinct from the wire ids") {
    constexpr std::array events{SoundEvent::beacon_activate, SoundEvent::beacon_ambient,
                                SoundEvent::beacon_deactivate, SoundEvent::beacon_power_select,
                                SoundEvent::flint_and_steel_use, SoundEvent::pumpkin_carve,
                                SoundEvent::fire_charge_use};
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto ids = version == 769 ? std::array{141, 142, 143, 144, 546, 1173, 531}
                                        : std::array{141, 142, 143, 144, 559, 1212, 543};
        const auto seed = version == 769 ? std::numeric_limits<std::int64_t>::min()
                                         : std::numeric_limits<std::int64_t>::max();
        protocol::Writer out;
        out.u8(0xab);
        for (const auto event : events) wire.sound(out, event, {0, 7, -9}, 0.875f, seed);
        protocol::Reader in(out.bytes());
        require(in.u8() == 0xab, "retained packet prefix");
        for (std::size_t i = 0; i < events.size(); ++i) {
            require(static_cast<std::size_t>(events[i]) == i + 1, "stable trace sound id");
            require(in.varint() == (version == 769 ? 0x6f : 0x6e) && in.varint() == ids[i] &&
                    in.varint() == 4 && in.i32() == 4 && in.i32() == 60 && in.i32() == -68 &&
                    in.f32() == 1.0f && in.f32() == 0.875f && in.i64() == seed, "block sound fields");
        }
        require(!in.remaining(), "no trailing sound fields");
    }
}
} // namespace
} // namespace circuit::test

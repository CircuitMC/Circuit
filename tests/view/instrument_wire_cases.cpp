// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <bit>
#include <limits>
#include <stdexcept>

namespace circuit::test {
namespace {
CIRCUIT_TEST("spyglass and goat horn sounds match both recorded packet formats") {
    using Wire = server::Wire;
    using protocol::Writer;
    for (int protocol : {769, 772}) {
        const Wire wire(protocol);
        const bool old = protocol == 769;
        const auto glass = [&](Wire::PlayerSound sound, int holder, std::uint64_t bits) {
            const auto seed = std::bit_cast<std::int64_t>(bits);
            const auto expected = Writer().varint(old ? 0x6f : 0x6e).varint(holder).varint(7)
                .i32(4).i32(-480).i32(4).f32(1).f32(1).i64(seed).take();
            require(wire.player_sound(sound, {.5, -60, .5}, 1, 1, seed) == expected, "player sound at feet");
        };
        glass(Wire::PlayerSound::spyglass_start, old ? 1396 : 1437, old ? 0xbb6c675dad167488ULL : 0xe15aa7b5479f5ee3ULL);
        glass(Wire::PlayerSound::spyglass_stop, old ? 1397 : 1438, old ? 0xd3a5cf92366a3e13ULL : 0xcef5c75473c569a7ULL);

        const auto horn = [&](const auto& holder, float range, float volume, std::uint64_t bits) {
            auto bytes = std::span<const std::byte>{holder};
            contracts::Instrument value;
            value.sound = contracts::item_sound(protocol, bytes).value();
            value.range = range;
            const auto seed = std::bit_cast<std::int64_t>(bits);
            const auto expected = Writer().varint(old ? 0x6e : 0x6d).raw(holder).varint(2)
                .varint(1).f32(volume).f32(1).i64(seed).take();
            require(bytes.empty() && wire.horn_sound(1, value, seed) == expected, "record sound with original holder");
        };
        horn(Writer().varint(old ? 731 : 756).take(), 256, 16, old ? 0x7461427bc1baee0aULL : 0x56a9fb59a517f677ULL);
        horn(Writer().varint(156).take(), 19.5f, 1.21875f, old ? 0xa9969c26a5cba1b3ULL : 0xb7052ecb7d02b9f7ULL);
        horn(Writer().varint(0).string("x:call").boolean(false).take(), 32, 2,
             old ? 0x36ad09396336d1dcULL : 0x22795ff93ca5a4f3ULL);
        horn(Writer().varint(0).string("x:call").boolean(true).f32(8).take(), 64, 4,
             old ? 0x57c30f71dcacafbbULL : 0x41f857eff8fb6cedULL);
        require(wire.cooldown("x:group", 140) == Writer().varint(old ? 0x17 : 0x16)
                    .string("x:group").varint(140).take(), "a custom cooldown group keeps the instrument duration");
        for (auto bytes : {Writer().varint(156).u8(0).take(), Writer().varint(0).take(), Writer().varint(156).take()}) {
            contracts::Instrument invalid;
            invalid.sound.bytes = bytes;
            invalid.range = bytes.size() == 2 ? std::numeric_limits<float>::infinity() : 16;
            try { (void)wire.horn_sound(1, invalid, 0); }
            catch (const std::invalid_argument&) { continue; }
            require(false, "malformed holder or nonfinite volume emitted");
        }
    }
}
} // namespace
} // namespace circuit::test

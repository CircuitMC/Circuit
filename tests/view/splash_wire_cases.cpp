// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <span>
#include <stdexcept>

namespace circuit::test {
namespace {
CIRCUIT_TEST("a splash potion uses the player sound category at the thrower's feet") {
    const auto check = [](int protocol, std::uint32_t pitch, std::uint64_t seed,
                          const std::array<std::uint8_t, 32>& bytes) {
        const server::Wire wire(protocol);
        const auto packet = wire.splash_sound(4, -480, 4, std::bit_cast<float>(pitch), std::bit_cast<std::int64_t>(seed));
        require(std::ranges::equal(packet, std::as_bytes(std::span{bytes})), "complete throw frame");
        for (float invalid : {0.0f, -0.01f, INFINITY, NAN}) {
            try { (void)wire.splash_sound(4, -480, 4, invalid, 0); }
            catch (const std::invalid_argument&) { continue; }
            require(false, "invalid pitch emitted");
        }
    };
    check(769, 0x3ef31b30u, 0x7eb25ce504063636ULL, {
        0x6f, 0xed, 0x0a, 0x07, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x04,
        0x3f, 0x00, 0x00, 0x00, 0x3e, 0xf3, 0x1b, 0x30, 0x7e, 0xb2, 0x5c, 0xe5, 0x04, 0x06, 0x36, 0x36});
    check(772, 0x3ee2bb7fu, 0xb4ab5bc0f2f7b620ULL, {
        0x6e, 0x96, 0x0b, 0x07, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x04,
        0x3f, 0x00, 0x00, 0x00, 0x3e, 0xe2, 0xbb, 0x7f, 0xb4, 0xab, 0x5b, 0xc0, 0xf2, 0xf7, 0xb6, 0x20});
}
} // namespace
} // namespace circuit::test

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
CIRCUIT_TEST("a snowball throw uses the release sound holder at the feet of the player") {
    const auto check = [](int protocol, std::uint32_t pitch, std::uint64_t seed,
                          const std::array<std::uint8_t, 32>& bytes) {
        const server::Wire wire(protocol);
        const auto packet = wire.snowball_sound(4, -480, 4, std::bit_cast<float>(pitch), std::bit_cast<std::int64_t>(seed));
        require(std::ranges::equal(packet, std::as_bytes(std::span{bytes})), "complete throw frame");
        for (float invalid : {0.0f, -0.01f, INFINITY, NAN}) {
            try { (void)wire.snowball_sound(4, -480, 4, invalid, 0); }
            catch (const std::invalid_argument&) { continue; }
            require(false, "invalid pitch emitted");
        }
    };
    check(769, 0x3eb9c9f8u, 0xee68a634d4a4f9d6ULL, {
        0x6f, 0xdd, 0x0a, 0x06, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x04,
        0x3f, 0x00, 0x00, 0x00, 0x3e, 0xb9, 0xc9, 0xf8, 0xee, 0x68, 0xa6, 0x34, 0xd4, 0xa4, 0xf9, 0xd6});
    check(772, 0x3eb14237u, 0xb87a47f9b7e73a6fULL, {
        0x6e, 0x86, 0x0b, 0x06, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x04,
        0x3f, 0x00, 0x00, 0x00, 0x3e, 0xb1, 0x42, 0x37, 0xb8, 0x7a, 0x47, 0xf9, 0xb7, 0xe7, 0x3a, 0x6f});
}
} // namespace
} // namespace circuit::test

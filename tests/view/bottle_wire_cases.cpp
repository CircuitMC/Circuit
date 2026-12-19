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
CIRCUIT_TEST("an experience bottle uses the neutral throw sound at the feet of the player") {
    const auto check = [](int protocol, std::uint32_t pitch, std::uint64_t seed,
                          const std::array<std::uint8_t, 32>& bytes) {
        const server::Wire wire(protocol);
        const auto packet = wire.bottle_sound(4, -480, 4, std::bit_cast<float>(pitch), std::bit_cast<std::int64_t>(seed));
        require(std::ranges::equal(packet, std::as_bytes(std::span{bytes})), "complete throw frame");
        for (float invalid : {0.0f, -0.01f, INFINITY, NAN}) {
            try { (void)wire.bottle_sound(4, -480, 4, invalid, 0); }
            catch (const std::invalid_argument&) { continue; }
            require(false, "invalid pitch emitted");
        }
    };
    check(769, 0x3ed61043u, 0x00fd3d9519eb0adbULL, {
        0x6f, 0x8a, 0x04, 0x06, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x04,
        0x3f, 0x00, 0x00, 0x00, 0x3e, 0xd6, 0x10, 0x43, 0x00, 0xfd, 0x3d, 0x95, 0x19, 0xeb, 0x0a, 0xdb});
    check(772, 0x3eaf99beu, 0x577a9f159a9edb52ULL, {
        0x6e, 0x96, 0x04, 0x06, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x04,
        0x3f, 0x00, 0x00, 0x00, 0x3e, 0xaf, 0x99, 0xbe, 0x57, 0x7a, 0x9f, 0x15, 0x9a, 0x9e, 0xdb, 0x52});
}
} // namespace
} // namespace circuit::test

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
CIRCUIT_TEST("an egg throw uses the release sound holder at the feet of the player") {
    const auto check = [](int protocol, std::uint32_t pitch, std::uint64_t seed,
                          const std::array<std::uint8_t, 32>& bytes) {
        const server::Wire wire(protocol);
        const auto packet = wire.egg_sound(4, -480, 4, std::bit_cast<float>(pitch), std::bit_cast<std::int64_t>(seed));
        require(std::ranges::equal(packet, std::as_bytes(std::span{bytes})), "complete throw frame");
        for (float invalid : {0.0f, -0.01f, INFINITY, NAN}) {
            try { (void)wire.egg_sound(4, -480, 4, invalid, 0); }
            catch (const std::invalid_argument&) { continue; }
            require(false, "invalid pitch emitted");
        }
    };
    check(769, 0x3eb89592u, 0x0171d067ae2b9d93ULL, {
        0x6f, 0xdd, 0x03, 0x07, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x04,
        0x3f, 0x00, 0x00, 0x00, 0x3e, 0xb8, 0x95, 0x92, 0x01, 0x71, 0xd0, 0x67, 0xae, 0x2b, 0x9d, 0x93});
    check(772, 0x3ead6899u, 0xde5326063d48349aULL, {
        0x6e, 0xe9, 0x03, 0x07, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x04,
        0x3f, 0x00, 0x00, 0x00, 0x3e, 0xad, 0x68, 0x99, 0xde, 0x53, 0x26, 0x06, 0x3d, 0x48, 0x34, 0x9a});
}
} // namespace
} // namespace circuit::test

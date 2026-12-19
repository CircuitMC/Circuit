// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <span>

namespace circuit::test {
namespace {
CIRCUIT_TEST("shearing sounds follow the target sheep with the source category and the shared sound seed") {
    const auto check = [](int protocol, int number, bool dispenser, std::uint64_t seed,
                          const std::array<std::uint8_t, 21>& captured) {
        const server::Wire wire(protocol);
        const auto packet = wire.shear_sound(number, dispenser, std::bit_cast<std::int64_t>(seed));
        require(std::ranges::equal(packet, std::as_bytes(std::span{captured})), "complete entity sound");
    };
    check(769, 3, false, 0x5bab8de7015bf9eaULL,
          {0x6e, 0xe8, 9, 7, 3, 0x3f, 0x80, 0, 0, 0x3f, 0x80, 0, 0, 0x5b, 0xab, 0x8d, 0xe7, 1, 0x5b, 0xf9, 0xea});
    check(772, 3, false, 0xb5a002dd9c400b20ULL,
          {0x6d, 0x90, 10, 7, 3, 0x3f, 0x80, 0, 0, 0x3f, 0x80, 0, 0, 0xb5, 0xa0, 2, 0xdd, 0x9c, 0x40, 0xb, 0x20});
    check(769, 32, true, 0x12b7be6a0ca5fe67ULL,
          {0x6e, 0xe8, 9, 4, 32, 0x3f, 0x80, 0, 0, 0x3f, 0x80, 0, 0, 0x12, 0xb7, 0xbe, 0x6a, 0xc, 0xa5, 0xfe, 0x67});
    check(772, 32, true, 0x377e81377a9d7b64ULL,
          {0x6d, 0x90, 10, 4, 32, 0x3f, 0x80, 0, 0, 0x3f, 0x80, 0, 0, 0x37, 0x7e, 0x81, 0x37, 0x7a, 0x9d, 0x7b, 0x64});
}
} // namespace
} // namespace circuit::test

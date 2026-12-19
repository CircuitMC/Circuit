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
CIRCUIT_TEST("a dye sound addresses the tracked sheep with a single or multibyte number") {
    const auto check = []<std::size_t N>(int protocol, int id, std::uint64_t seed,
                                          const std::array<std::uint8_t, N>& raw) {
        const auto frame = server::Wire(protocol).sheep_dye_sound(id, std::bit_cast<std::int64_t>(seed));
        require(std::ranges::equal(frame, std::as_bytes(std::span{raw})), "complete sound entity frame");
    };
    check(769, 3, 0x0accd71157438d64ULL, std::array<std::uint8_t, 21>{
        0x6e, 0xdc, 3, 7, 3, 0x3f, 0x80, 0, 0, 0x3f, 0x80, 0, 0, 0x0a, 0xcc, 0xd7, 0x11, 0x57, 0x43, 0x8d, 0x64});
    check(772, 3, 0x3f43b61f6e960d23ULL, std::array<std::uint8_t, 21>{
        0x6d, 0xe8, 3, 7, 3, 0x3f, 0x80, 0, 0, 0x3f, 0x80, 0, 0, 0x3f, 0x43, 0xb6, 0x1f, 0x6e, 0x96, 0x0d, 0x23});
    check(769, 152, 0xd619f8e00870d3f6ULL, std::array<std::uint8_t, 22>{
        0x6e, 0xdc, 3, 7, 0x98, 1, 0x3f, 0x80, 0, 0, 0x3f, 0x80, 0, 0, 0xd6, 0x19, 0xf8, 0xe0, 8, 0x70, 0xd3, 0xf6});
    check(772, 152, 0x3a43f31fd32684ceULL, std::array<std::uint8_t, 22>{
        0x6d, 0xe8, 3, 7, 0x98, 1, 0x3f, 0x80, 0, 0, 0x3f, 0x80, 0, 0, 0x3a, 0x43, 0xf3, 0x1f, 0xd3, 0x26, 0x84, 0xce});
}
} // namespace
} // namespace circuit::test

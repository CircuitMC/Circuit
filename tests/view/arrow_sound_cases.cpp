// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <bit>
#include <limits>
#include <stdexcept>

namespace circuit::test {
namespace {
CIRCUIT_TEST("bow and arrow sounds keep their signed source coordinates and independent sound categories") {
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol, {});
        const auto check = [&](bool impact, int x, int y, int z, std::uint32_t pitch, std::int64_t seed, std::string_view hex) {
            auto bytes = wire.arrow_sound(impact, x, y, z, std::bit_cast<float>(pitch), seed);
            constexpr std::string_view digits = "0123456789abcdef";
            std::string encoded;
            for (auto b : bytes) {
                encoded.push_back(digits[std::to_integer<int>(b) >> 4]);
                encoded.push_back(digits[std::to_integer<int>(b) & 15]);
            }
            require(encoded == hex, "full sound packet from a release or a diagonal wall impact");
        };
        if (protocol == 769) {
            check(false, 4, -480, 4, 0x3fa71a84U, 6523238044603271601LL,
                  "6f550700000004fffffe20000000043f8000003fa71a845a873270a1e449b1");
            check(true, -62, -457, 71, 0x3f978235U, -385331808473543588LL,
                  "6f5306ffffffc2fffffe37000000473f8000003f978235faa706c303468c5c");
        } else {
            check(false, 4, -480, 4, 0x3fa59af0U, 663661646602243603LL,
                  "6e550700000004fffffe20000000043f8000003fa59af00935ccc058c70e13");
            check(true, -64, -456, 71, 0x3f9d50bbU, 8729407224675782656LL,
                  "6e5306ffffffc0fffffe38000000473f8000003f9d50bb7925159ed6875000");
        }
        for (float pitch : {0.f, -1.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
            bool rejected{};
            try { (void)wire.arrow_sound(false, 0, 0, 0, pitch, 1); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "pitch must be finite and positive");
        }
    }
}
} // namespace
} // namespace circuit::test

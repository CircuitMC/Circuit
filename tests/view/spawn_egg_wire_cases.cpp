// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <bit>
#include <limits>
#include <stdexcept>

namespace circuit::test {
namespace {
CIRCUIT_TEST("spawn egg calls preserve both versions' neutral and hostile sound packets") {
    using enum contracts::AnimalSpecies;
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol, {});
        const auto check = [&](std::optional<contracts::AnimalSpecies> animal, std::uint32_t pitch,
                               std::int64_t seed, std::string_view hex) {
            const auto bytes = wire.spawn_egg_sound(animal, 4, -472, 20, std::bit_cast<float>(pitch), seed);
            constexpr std::string_view digits = "0123456789abcdef";
            std::string encoded;
            for (auto b : bytes) {
                encoded.push_back(digits[std::to_integer<int>(b) >> 4]);
                encoded.push_back(digits[std::to_integer<int>(b) & 15]);
            }
            require(encoded == hex, "captured ambient sound");
        };
        if (protocol == 769) {
            check(cow, 0x3f6bb0eeU, 274314607835036393LL,
                  "6ff0020600000004fffffe28000000143ecccccd3f6bb0ee03ce8faeb4b53ae9");
            check(pig, 0x3f7eb9eeU, 9156403688255917707LL,
                  "6fcb080600000004fffffe28000000143f8000003f7eb9ee7f1214a44a920e8b");
            check(chicken, 0x3f72cd14U, 502816590447618348LL,
                  "6fb2020600000004fffffe28000000143f8000003f72cd1406fa5d0664cda92c");
            check(sheep, 0x3f909ef1U, 638504770272941976LL,
                  "6fe5090600000004fffffe28000000143f8000003f909ef108dc6cb4a382d798");
            check(std::nullopt, 0x3f80f5bcU, 48348810991427754LL,
                  "6ff9030500000004fffffe28000000143f8000003f80f5bc00abc4fcc874e0aa");
        } else {
            check(cow, 0x3f9508a2U, 7828356089479613115LL,
                  "6ef2020600000004fffffe28000000143ecccccd3f9508a26ca3e86310b2cabb");
            check(pig, 0x3f81f529U, -4650904388898275550LL,
                  "6ef3080600000004fffffe28000000143f8000003f81f529bf74ab198f69bf22");
            check(chicken, 0x3f65a552U, -6890797702487340047LL,
                  "6eb4020600000004fffffe28000000143f8000003f65a552a05ef7ffa42a0bf1");
            check(sheep, 0x3f7d1338U, -7092667547979781183LL,
                  "6e8d0a0600000004fffffe28000000143f8000003f7d13389d91c87194b96bc1");
            check(std::nullopt, 0x3f9575caU, -8686117721925289141LL,
                  "6e85040500000004fffffe28000000143f8000003f9575ca8774b5f3f36afb4b");
        }
        const auto rejects = [&](std::optional<contracts::AnimalSpecies> animal, float pitch) {
            try {
                (void)wire.spawn_egg_sound(animal, 0, 0, 0, pitch, 0);
                return false;
            } catch (const std::invalid_argument&) { return true; }
        };
        require(rejects(contracts::AnimalSpecies{}, 1) && rejects(std::nullopt, 0) && rejects(pig, -1) &&
                rejects(cow, std::numeric_limits<float>::infinity()) &&
                rejects(sheep, std::numeric_limits<float>::quiet_NaN()), "reject unknown species and invalid pitch");
    }
}
} // namespace
} // namespace circuit::test

// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <bit>
#include <limits>
#include <stdexcept>

namespace circuit::test {
namespace {
CIRCUIT_TEST("animal wounds and deaths preserve the captured neutral sound packets for each species") {
    using enum contracts::AnimalSpecies;
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol, {});
        const auto check = [&](contracts::AnimalSpecies species, bool death, int x8, std::uint32_t pitch,
                               std::int64_t seed, std::string_view hex) {
            const auto bytes = wire.animal_hurt_sound(species, death, x8, -480, 44, std::bit_cast<float>(pitch), seed);
            constexpr std::string_view digits = "0123456789abcdef";
            std::string encoded;
            for (auto b : bytes) {
                encoded.push_back(digits[std::to_integer<int>(b) >> 4]);
                encoded.push_back(digits[std::to_integer<int>(b) & 15]);
            }
            require(encoded == hex, "exact sound position, holder, volume, pitch and seed");
        };
        if (protocol == 769) {
            check(cow, false, -60, 0x3f64652fU, -7043123241764798957LL,
                  "6ff20206ffffffc4fffffe200000002c3ecccccd3f64652f9e41ccba494fbe13");
            check(cow, true, 20, 0x3fc987edU, -6161682302125904589LL,
                  "6ff1020600000014fffffe200000002c3ecccccd3fc987edaa7d4e979af96d33");
            check(sheep, false, -44, 0x3f5575a1U, 7440254175504535587LL,
                  "6fe70906ffffffd4fffffe200000002c3f8000003f5575a1674117c0a1909023");
            check(sheep, true, 36, 0x3fcbed65U, 2149793698663380287LL,
                  "6fe6090600000024fffffe200000002c3f8000003fcbed651dd599fa9534353f");
            check(pig, false, -28, 0x3f765e83U, 8953654857476077930LL,
                  "6fcd0806ffffffe4fffffe200000002c3f8000003f765e837c41c5a7854ff96a");
            check(pig, true, 52, 0x3fc29fcfU, -4097058487637738607LL,
                  "6fcc080600000034fffffe200000002c3f8000003fc29fcfc72453033c5a7b91");
            check(chicken, false, -12, 0x3f6e977aU, -6910315439682130395LL,
                  "6fb50206fffffff4fffffe200000002c3f8000003f6e977aa019a0b853d96e25");
            check(chicken, true, 68, 0x3fd19410U, -3816303726455173605LL,
                  "6fb3020600000044fffffe200000002c3f8000003fd19410cb09c3fafda3ce1b");
        } else {
            check(cow, false, -60, 0x3f8b2ae2U, 7699993954098200357LL,
                  "6ef40206ffffffc4fffffe200000002c3ecccccd3f8b2ae26adbdfb476adbf25");
            check(cow, true, 20, 0x3fc44b7bU, -7990758675516877300LL,
                  "6ef3020600000014fffffe200000002c3ecccccd3fc44b7b911b1f524bf2160c");
            check(sheep, false, -44, 0x3f85d3edU, 4876056603332764355LL,
                  "6e8f0a06ffffffd4fffffe200000002c3f8000003f85d3ed43ab3ba57258e2c3");
            check(sheep, true, 36, 0x3fba8d89U, -5626725122417907100LL,
                  "6e8e0a0600000024fffffe200000002c3f8000003fba8d89b1e9db501583aa64");
            check(pig, false, -28, 0x3f8b07b4U, 1313450610767550045LL,
                  "6ef50806ffffffe4fffffe200000002c3f8000003f8b07b4123a505f1cd1d65d");
            check(pig, true, 52, 0x3fc4404aU, -325611863228579838LL,
                  "6ef4080600000034fffffe200000002c3f8000003fc4404afb7b31bc4d9b8002");
            check(chicken, false, -12, 0x3f876ebcU, 5030606336951450906LL,
                  "6eb70206fffffff4fffffe200000002c3f8000003f876ebc45d04dcf66d1fd1a");
            check(chicken, true, 68, 0x3fd0cfa3U, -1201301491150013089LL,
                  "6eb5020600000044fffffe200000002c3f8000003fd0cfa3ef541ea897db3d5f");
        }
        const auto rejects = [&](contracts::AnimalSpecies species, float pitch) {
            try { (void)wire.animal_hurt_sound(species, false, 0, 0, 0, pitch, 0); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        require(rejects({}, 1) && rejects(chicken, 0) && rejects(cow, -1) &&
                rejects(sheep, std::numeric_limits<float>::quiet_NaN()) &&
                rejects(pig, std::numeric_limits<float>::infinity()), "reject unknown species and invalid pitches");
    }
}
} // namespace
} // namespace circuit::test

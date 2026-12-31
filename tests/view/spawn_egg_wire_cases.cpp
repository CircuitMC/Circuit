// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/protocol/sound_tables.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <circuit/protocol/framing.hpp>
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

CIRCUIT_TEST("hostile spawn eggs match each captured dispenser ambient packet at negative Y") {
    using Voice = server::Wire::HostileVoice;
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol, {});
        const auto check = [&](Voice voice, std::uint32_t pitch, std::int64_t seed, std::string_view hex) {
            const auto bytes = wire.spawn_egg_sound({}, 4, -480, 20, std::bit_cast<float>(pitch), seed, voice);
            constexpr std::string_view digits = "0123456789abcdef";
            std::string encoded;
            for (auto b : bytes) {
                encoded.push_back(digits[std::to_integer<int>(b) >> 4]);
                encoded.push_back(digits[std::to_integer<int>(b) & 15]);
            }
            require(encoded == hex, "hostile holder, category, volume, position, pitch and seed");
        };
        if (protocol == 769) {
            check(Voice::zombie, 0x3f80c281U, -4443855625518096422LL,
                  "6fda0c0500000004fffffe20000000143f8000003f80c281c25440da67df5fda");
            check(Voice::drowned, 0x3f68d42eU, -4587761922169324514LL,
                  "6fd3030500000004fffffe20000000143f8000003f68d42ec054fed6bb08bc1e");
            check(Voice::zombified_piglin, 0x3f8d2ce0U, 7143314846312918802LL,
                  "6fe60c0500000004fffffe20000000143f8000003f8d2ce0632227017d416f12");
            check(Voice::skeleton, 0x3f8192fbU, -4362411979852431764LL,
                  "6f820a0500000004fffffe20000000143f8000003f8192fbc375996ad8fcbe6c");
            check(Voice::stray, 0x3f8de193U, 5019418970611800556LL,
                  "6f830b0500000004fffffe20000000143f8000003f8de19345a88ef5b22c59ec");
            check(Voice::bogged, 0x3f8fc5f3U, -915476746361124412LL,
                  "6faa010500000004fffffe20000000143f8000003f8fc5f3f34b92bfe503c9c4");
        } else {
            check(Voice::zombie, 0x3f7222aeU, -1421074591398185638LL,
                  "6ea60d0500000004fffffe20000000143f8000003f7222aeec4754303460b55a");
            check(Voice::drowned, 0x3f8cbe78U, 3712191386098463838LL,
                  "6edf030500000004fffffe20000000143f8000003f8cbe7833845a65caa9f45e");
            check(Voice::zombified_piglin, 0x3f509a12U, -1576319232607570343LL,
                  "6eb20d0500000004fffffe20000000143f8000003f509a12ea1fca0277cf3659");
            check(Voice::skeleton, 0x3f5fa277U, 8517054859239783964LL,
                  "6eab0a0500000004fffffe20000000143f8000003f5fa2777632a844e9807e1c");
            check(Voice::stray, 0x3f8655d2U, 494350880897811207LL,
                  "6eac0b0500000004fffffe20000000143f8000003f8655d206dc4981ca50c307");
            check(Voice::bogged, 0x3f879881U, 8437444165807152897LL,
                  "6eaa010500000004fffffe20000000143f8000003f8798817517d2c3eb209f01");
        }
        for (auto voice : {Voice::creeper, Voice::submerged}) {
            bool rejected{};
            try { (void)wire.spawn_egg_sound({}, 4, -480, 20, 1.f, 1, voice); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "no ambient call for a creeper or a submerged hurt voice");
        }
    }
}

CIRCUIT_TEST("happy ghast and ghastling sound packets name the right registry entries") {
    using Voice = server::Wire::HostileVoice;
    const server::Wire wire(772, {});
    const auto names = protocol::detail::sound_table(772);
    const auto check = [&](const auto& bytes, std::string_view name) {
        const auto holder = protocol::open_packet(bytes).value().fields.varint().value();
        require(holder > 0 && std::cmp_less_equal(holder, names.size()) &&
                names[static_cast<std::size_t>(holder - 1)] == name, name);
    };
    for (auto voice : {Voice::happy_ghast, Voice::ghastling}) {
        const std::string prefix = voice == Voice::happy_ghast ? "minecraft:entity.happy_ghast." : "minecraft:entity.ghastling.";
        check(wire.spawn_egg_sound({}, 4, -480, 20, 1.f, 1, voice), prefix + "ambient");
        check(wire.hostile_hurt_sound(voice, false, 4, -480, 20, 1.f, 1), prefix + "hurt");
        check(wire.hostile_hurt_sound(voice, true, 4, -480, 20, 1.f, 1), prefix + "death");
    }
    check(wire.ghastling_sound(132, 1), "minecraft:entity.ghastling.spawn");
}

CIRCUIT_TEST("spider eggs and direct hits use the complete wire holder for each sound") {
    constexpr auto spider = server::Wire::HostileVoice::spider;
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol, {});
        const auto check = [&](bool egg, bool death, std::uint32_t pitch, std::int64_t seed, std::string_view hex) {
            const auto f = std::bit_cast<float>(pitch);
            const auto bytes = egg ? wire.spawn_egg_sound({}, 4, -472, 20, f, seed, spider) :
                                     wire.hostile_hurt_sound(spider, death, 4, -480, 20, f, seed);
            constexpr std::string_view digits = "0123456789abcdef";
            std::string encoded;
            for (auto b : bytes) {
                encoded.push_back(digits[std::to_integer<int>(b) >> 4]);
                encoded.push_back(digits[std::to_integer<int>(b) & 15]);
            }
            require(encoded == hex, "raw spider holder, precise location and pitch");
        };
        if (protocol == 769) {
            check(true, false, 0x3f7d8f36U, 4178253391746901292LL,
                  "6fe80a0500000004fffffe28000000143f8000003f7d8f3639fc23528ca5252c");
            check(false, false, 0x3f883af5U, -270371988911077657LL,
                  "6fea0a0500000004fffffe20000000143f8000003f883af5fc3f721bcbbd46e7");
            check(false, true, 0x3f6d966dU, -3555908659084016610LL,
                  "6fe90a0500000004fffffe20000000143f8000003f6d966dcea6dfea218fc41e");
        } else {
            check(true, false, 0x3f9146f7U, 924378050349432659LL,
                  "6e910b0500000004fffffe28000000143f8000003f9146f70cd40cf0713eff53");
            check(false, false, 0x3f70097eU, 7454890238663146995LL,
                  "6e930b0500000004fffffe20000000143f8000003f70097e6775172ca30b3df3");
            check(false, true, 0x3f94625aU, -5534471959142728891LL,
                  "6e920b0500000004fffffe20000000143f8000003f94625ab3319b1377effb45");
        }
    }
}
} // namespace
} // namespace circuit::test

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/mob_types.hpp>
#include <circuit/contracts/skeleton.hpp>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>

namespace circuit::contracts {

// In animal damage traces an integer health value keeps its historic
// encoding. Only a nonintegral value carries the exact binary32 bits.
// This field is not the packed pair in animal_strike. A saved attribute can
// raise health above the limit of the kind: such a value is written with the
// sign that no health has, so that the plain forms keep their limits.
inline constexpr float raised_health_limit = 1024.f;
namespace health_detail {
template<unsigned Maximum>
[[nodiscard]] inline std::optional<float> read(std::uint64_t bits) noexcept {
    if (bits <= Maximum) return static_cast<float>(bits);
    if (bits >> 32 != 1) return std::nullopt;
    const float hp = std::bit_cast<float>(static_cast<std::uint32_t>(bits));
    if (-hp > Maximum && -hp <= raised_health_limit) return -hp;
    if (!(hp > 0 && hp < Maximum) || hp == std::floor(hp)) return std::nullopt;
    return hp;
}

template<unsigned Maximum>
[[nodiscard]] inline std::uint64_t encode(float hp) noexcept {
    if (hp > Maximum && hp <= raised_health_limit) return (std::uint64_t{1} << 32) | std::bit_cast<std::uint32_t>(-hp);
    if (!(hp >= 0 && hp <= Maximum) || std::signbit(hp)) return UINT64_MAX;
    if (hp == std::floor(hp)) return static_cast<std::uint64_t>(hp);
    return (std::uint64_t{1} << 32) | std::bit_cast<std::uint32_t>(hp);
}

} // namespace health_detail

[[nodiscard]] inline std::optional<float> read_animal_health(std::uint64_t bits) noexcept {
    return health_detail::read<10>(bits);
}

[[nodiscard]] inline std::uint64_t encode_animal_health(float hp) noexcept {
    return health_detail::encode<10>(hp);
}

// Hostile records keep the same canonical representation but admit
// the full twenty points of an adult or baby zombie.
[[nodiscard]] inline std::optional<float> read_hostile_health(std::uint64_t bits) noexcept {
    return health_detail::read<20>(bits);
}

[[nodiscard]] inline std::uint64_t encode_hostile_health(float hp) noexcept {
    return health_detail::encode<20>(hp);
}

// A resisted fall uses the ordinary health field in the low 33 bits
// and a separately validated Resistance amplifier. Void hits cannot use it.
inline constexpr std::uint64_t resisted_fall = std::uint64_t{1} << 63;

inline constexpr std::uint64_t hostile_fall = std::uint64_t{1} << 62;
inline constexpr std::uint64_t hostile_submerged = std::uint64_t{1} << 59;
inline constexpr std::uint64_t hostile_drowned = std::uint64_t{1} << 60;
inline constexpr std::uint64_t hostile_baby = std::uint64_t{1} << 61;
inline constexpr std::uint64_t hostile_skeleton_mask = std::uint64_t{3} << 57;
inline constexpr std::uint64_t hostile_zombified_piglin = std::uint64_t{1} << 56;
inline constexpr std::uint64_t hostile_creeper = std::uint64_t{1} << 47;
inline constexpr std::uint64_t hostile_creeper_silent = std::uint64_t{1} << 46;
// Bit 45 belongs only to a fully resisted zombie, drowned or skeleton
// landing. The older piglin proof requires its own species bit instead.
inline constexpr std::uint64_t hostile_undead_resistance = std::uint64_t{1} << 45;
inline constexpr std::uint64_t hostile_undead_silent = std::uint64_t{1} << 44;
inline constexpr std::uint64_t hostile_spider = std::uint64_t{1} << 43;
inline constexpr std::uint64_t hostile_cave_spider = std::uint64_t{1} << 42;
inline constexpr std::uint64_t hostile_spider_silent = std::uint64_t{1} << 41;

[[nodiscard]] constexpr SkeletonSpecies hostile_fall_species(std::uint64_t after) noexcept {
    return static_cast<SkeletonSpecies>((after & hostile_skeleton_mask) >> 57);
}

[[nodiscard]] inline std::uint64_t encode_hostile_fall(float hp, bool baby, bool drowned = false,
                                                      bool submerged = false,
                                                      SkeletonSpecies species = SkeletonSpecies::none,
                                                      bool piglin = false) noexcept {
    if (piglin && (drowned || species != SkeletonSpecies::none)) return UINT64_MAX;
    if (submerged && !drowned) return UINT64_MAX;
    if (species != SkeletonSpecies::none && (baby || drowned || !skeleton_species_valid(species))) return UINT64_MAX;
    return encode_hostile_health(hp) | hostile_fall | (static_cast<std::uint64_t>(species) << 57) |
           (baby ? hostile_baby : 0) | (piglin ? hostile_zombified_piglin : 0) |
           (drowned ? hostile_drowned : 0) | (submerged ? hostile_submerged : 0);
}

// A converted pig can keep Resistance. Its original payload is unchanged.
[[nodiscard]] inline std::uint64_t encode_resisted_piglin_fall(float hp, bool baby, std::uint8_t amplifier) noexcept {
    if (amplifier < 4 || !(hp > 0)) return UINT64_MAX;
    return encode_hostile_fall(hp, baby, false, false, SkeletonSpecies::none, true) |
           resisted_fall | (std::uint64_t{amplifier} << 48);
}

[[nodiscard]] inline std::uint64_t encode_resisted_undead_fall(
    float hp, bool baby, bool drowned, bool submerged, SkeletonSpecies species, std::uint8_t amplifier) noexcept {
    if (amplifier < 4 || !(hp > 0) || (hp > skeleton_max_health(species) && hp <= 20.f)) return UINT64_MAX;
    return encode_hostile_fall(hp, baby, drowned, submerged, species) |
           hostile_undead_resistance | resisted_fall | (std::uint64_t{amplifier} << 48);
}

[[nodiscard]] inline std::uint64_t encode_creeper_fall(float hp, bool silent, std::uint8_t resistance = 0) noexcept {
    if (resistance && (resistance < 4 || !(hp > 0))) return UINT64_MAX;
    return encode_hostile_health(hp) | hostile_fall | hostile_creeper | (silent ? hostile_creeper_silent : 0) |
           (resistance ? resisted_fall | (std::uint64_t{resistance} << 48) : 0);
}

[[nodiscard]] inline std::uint64_t encode_spider_fall(float hp, bool cave, bool silent, std::uint8_t resistance = 0) noexcept {
    const auto life = cave ? health_detail::encode<12>(hp) : health_detail::encode<16>(hp);
    if (life == UINT64_MAX || (resistance && (resistance < 4 || !(hp > 0)))) return UINT64_MAX;
    return life | hostile_fall | hostile_spider | (cave ? hostile_cave_spider : 0) |
           (silent ? hostile_spider_silent : 0) |
           (resistance ? resisted_fall | (std::uint64_t{resistance} << 48) : 0);
}

// The health payload stays canonical. Only an independently identified
// ground species may use its own ceiling instead of the old twenty points.
[[nodiscard]] inline std::optional<float> read_ground_health(GroundSpecies species, std::uint64_t bits) noexcept {
    switch (species) {
    case GroundSpecies::silverfish: return health_detail::read<8>(bits);
    case GroundSpecies::iron_golem: return health_detail::read<100>(bits);
    case GroundSpecies::enderman: return health_detail::read<40>(bits);
    case GroundSpecies::blaze: return health_detail::read<20>(bits);
    case GroundSpecies::ghast: return health_detail::read<10>(bits);
    case GroundSpecies::witch: return health_detail::read<26>(bits);
    case GroundSpecies::cat: return health_detail::read<10>(bits);
    case GroundSpecies::breeze: return health_detail::read<30>(bits);
    case GroundSpecies::villager: case GroundSpecies::zombie_villager: return health_detail::read<20>(bits);
    case GroundSpecies::donkey: case GroundSpecies::mule:
    case GroundSpecies::skeleton_horse: case GroundSpecies::zombie_horse:
    case GroundSpecies::llama: case GroundSpecies::trader_llama:
    case GroundSpecies::horse: return health_detail::read<1024>(bits);
    case GroundSpecies::giant: return health_detail::read<100>(bits);
    case GroundSpecies::creaking: return health_detail::read<1>(bits);
    case GroundSpecies::bat: return health_detail::read<6>(bits);
    case GroundSpecies::parrot: return health_detail::read<6>(bits);
    case GroundSpecies::wolf: return health_detail::read<40>(bits);
    case GroundSpecies::ocelot: return health_detail::read<10>(bits);
    case GroundSpecies::turtle: return health_detail::read<30>(bits);
    case GroundSpecies::squid: return health_detail::read<10>(bits);
    case GroundSpecies::glow_squid: return health_detail::read<10>(bits);
    case GroundSpecies::dolphin: return health_detail::read<10>(bits);
    case GroundSpecies::axolotl: return health_detail::read<14>(bits);
    case GroundSpecies::frog: return health_detail::read<10>(bits);
    case GroundSpecies::tadpole: return health_detail::read<6>(bits);
    case GroundSpecies::bee: return health_detail::read<10>(bits);
    case GroundSpecies::armadillo: return health_detail::read<12>(bits);
    case GroundSpecies::goat: return health_detail::read<10>(bits);
    case GroundSpecies::panda: return health_detail::read<20>(bits);
    case GroundSpecies::fox: return health_detail::read<10>(bits);
    case GroundSpecies::rabbit: return health_detail::read<3>(bits);
    case GroundSpecies::polar_bear: return health_detail::read<30>(bits);
    case GroundSpecies::mooshroom: return health_detail::read<10>(bits);
    case GroundSpecies::sniffer: return health_detail::read<14>(bits);
    case GroundSpecies::wandering_trader: return health_detail::read<20>(bits);
    case GroundSpecies::wither: return health_detail::read<300>(bits);
    case GroundSpecies::snow_golem: return health_detail::read<4>(bits);
    case GroundSpecies::shulker: return health_detail::read<30>(bits);
    case GroundSpecies::guardian: return health_detail::read<30>(bits);
    case GroundSpecies::elder_guardian: return health_detail::read<80>(bits);
    case GroundSpecies::phantom: return health_detail::read<20>(bits);
    case GroundSpecies::pillager: return health_detail::read<24>(bits);
    case GroundSpecies::vindicator: return health_detail::read<24>(bits);
    case GroundSpecies::evoker: return health_detail::read<24>(bits);
    case GroundSpecies::ravager: return health_detail::read<100>(bits);
    case GroundSpecies::vex: return health_detail::read<14>(bits);
    case GroundSpecies::illusioner: return health_detail::read<32>(bits);
    case GroundSpecies::armor_stand: return health_detail::read<20>(bits);
    case GroundSpecies::camel: return health_detail::read<32>(bits);
    case GroundSpecies::allay: return health_detail::read<20>(bits);
    case GroundSpecies::hoglin: return health_detail::read<40>(bits);
    case GroundSpecies::piglin: return health_detail::read<16>(bits);
    case GroundSpecies::piglin_brute: return health_detail::read<50>(bits);
    case GroundSpecies::zoglin: return health_detail::read<40>(bits);
    case GroundSpecies::happy_ghast:
    case GroundSpecies::strider: return health_detail::read<20>(bits);
    case GroundSpecies::warden: return health_detail::read<500>(bits);
    case GroundSpecies::slime: case GroundSpecies::magma_cube: return health_detail::read<1024>(bits);
    }
    return std::nullopt;
}

[[nodiscard]] inline std::uint64_t encode_ground_health(GroundSpecies species, float hp) noexcept {
    switch (species) {
    case GroundSpecies::silverfish: return health_detail::encode<8>(hp);
    case GroundSpecies::iron_golem: return health_detail::encode<100>(hp);
    case GroundSpecies::enderman: return health_detail::encode<40>(hp);
    case GroundSpecies::blaze: return health_detail::encode<20>(hp);
    case GroundSpecies::ghast: return health_detail::encode<10>(hp);
    case GroundSpecies::witch: return health_detail::encode<26>(hp);
    case GroundSpecies::cat: return health_detail::encode<10>(hp);
    case GroundSpecies::breeze: return health_detail::encode<30>(hp);
    case GroundSpecies::villager: case GroundSpecies::zombie_villager: return health_detail::encode<20>(hp);
    case GroundSpecies::donkey: case GroundSpecies::mule:
    case GroundSpecies::skeleton_horse: case GroundSpecies::zombie_horse:
    case GroundSpecies::llama: case GroundSpecies::trader_llama:
    case GroundSpecies::horse: return health_detail::encode<1024>(hp);
    case GroundSpecies::giant: return health_detail::encode<100>(hp);
    case GroundSpecies::creaking: return health_detail::encode<1>(hp);
    case GroundSpecies::bat: return health_detail::encode<6>(hp);
    case GroundSpecies::parrot: return health_detail::encode<6>(hp);
    case GroundSpecies::wolf: return health_detail::encode<40>(hp);
    case GroundSpecies::ocelot: return health_detail::encode<10>(hp);
    case GroundSpecies::turtle: return health_detail::encode<30>(hp);
    case GroundSpecies::squid: return health_detail::encode<10>(hp);
    case GroundSpecies::glow_squid: return health_detail::encode<10>(hp);
    case GroundSpecies::dolphin: return health_detail::encode<10>(hp);
    case GroundSpecies::axolotl: return health_detail::encode<14>(hp);
    case GroundSpecies::frog: return health_detail::encode<10>(hp);
    case GroundSpecies::tadpole: return health_detail::encode<6>(hp);
    case GroundSpecies::bee: return health_detail::encode<10>(hp);
    case GroundSpecies::armadillo: return health_detail::encode<12>(hp);
    case GroundSpecies::goat: return health_detail::encode<10>(hp);
    case GroundSpecies::panda: return health_detail::encode<20>(hp);
    case GroundSpecies::fox: return health_detail::encode<10>(hp);
    case GroundSpecies::rabbit: return health_detail::encode<3>(hp);
    case GroundSpecies::polar_bear: return health_detail::encode<30>(hp);
    case GroundSpecies::mooshroom: return health_detail::encode<10>(hp);
    case GroundSpecies::sniffer: return health_detail::encode<14>(hp);
    case GroundSpecies::wandering_trader: return health_detail::encode<20>(hp);
    case GroundSpecies::wither: return health_detail::encode<300>(hp);
    case GroundSpecies::snow_golem: return health_detail::encode<4>(hp);
    case GroundSpecies::shulker: return health_detail::encode<30>(hp);
    case GroundSpecies::guardian: return health_detail::encode<30>(hp);
    case GroundSpecies::elder_guardian: return health_detail::encode<80>(hp);
    case GroundSpecies::phantom: return health_detail::encode<20>(hp);
    case GroundSpecies::pillager: return health_detail::encode<24>(hp);
    case GroundSpecies::vindicator: return health_detail::encode<24>(hp);
    case GroundSpecies::evoker: return health_detail::encode<24>(hp);
    case GroundSpecies::ravager: return health_detail::encode<100>(hp);
    case GroundSpecies::vex: return health_detail::encode<14>(hp);
    case GroundSpecies::illusioner: return health_detail::encode<32>(hp);
    case GroundSpecies::armor_stand: return health_detail::encode<20>(hp);
    case GroundSpecies::camel: return health_detail::encode<32>(hp);
    case GroundSpecies::allay: return health_detail::encode<20>(hp);
    case GroundSpecies::hoglin: return health_detail::encode<40>(hp);
    case GroundSpecies::piglin: return health_detail::encode<16>(hp);
    case GroundSpecies::piglin_brute: return health_detail::encode<50>(hp);
    case GroundSpecies::zoglin: return health_detail::encode<40>(hp);
    case GroundSpecies::happy_ghast:
    case GroundSpecies::strider: return health_detail::encode<20>(hp);
    case GroundSpecies::warden: return health_detail::encode<500>(hp);
    case GroundSpecies::slime: case GroundSpecies::magma_cube: return health_detail::encode<1024>(hp);
    }
    return UINT64_MAX;
}

// The low seven bits are disjoint from all older species. Nonzero low
// codes also reserve three discriminator bits that would otherwise name
// a spider. A spider always has zero in the low seven bits.
inline constexpr std::uint64_t ground_fall_mask = 127ULL << 34;
// Bit 45 is only a resistance marker on the undead path. The low
// seven bits are always clear there, leaving a second ground bank.
// Keep bit 44 out of both banks so husks retain their silent bit.
inline constexpr std::uint64_t ground_fall_signature = 0xbffULL << 34;
inline constexpr std::uint64_t ground_fall_silent = 1ULL << 33;
struct GroundFallTag {
    GroundSpecies species;
    std::uint16_t code;
    bool small{};
};
inline constexpr std::array ground_fall_tags{
    GroundFallTag{GroundSpecies::silverfish, 0x35},
    GroundFallTag{GroundSpecies::iron_golem, 0x4a},
    GroundFallTag{GroundSpecies::enderman, 0x1b},
    GroundFallTag{GroundSpecies::warden, 0x2e},
    GroundFallTag{GroundSpecies::witch, 0x38},
    GroundFallTag{GroundSpecies::villager, 0x47},
    GroundFallTag{GroundSpecies::zombie_villager, 0x51},
    GroundFallTag{GroundSpecies::horse, 0x3b5},
    GroundFallTag{GroundSpecies::armor_stand, 0x3ca},
    GroundFallTag{GroundSpecies::camel, 0x39b},
    GroundFallTag{GroundSpecies::hoglin, 0x3b8},
    GroundFallTag{GroundSpecies::piglin, 0x3c7},
    GroundFallTag{GroundSpecies::piglin_brute, 0x3d1},
    GroundFallTag{GroundSpecies::zoglin, 0x3a3},
    GroundFallTag{GroundSpecies::strider, 0x3fe},
    GroundFallTag{GroundSpecies::donkey, 0x3ed},
    GroundFallTag{GroundSpecies::mule, 0x396},
    GroundFallTag{GroundSpecies::skeleton_horse, 0x37b},
    GroundFallTag{GroundSpecies::zombie_horse, 0x374},
    GroundFallTag{GroundSpecies::llama, 0x368},
    GroundFallTag{GroundSpecies::trader_llama, 0x35d},
    GroundFallTag{GroundSpecies::pillager, 0x352},
    GroundFallTag{GroundSpecies::vindicator, 0x32f},
    GroundFallTag{GroundSpecies::evoker, 0x2f9},
    GroundFallTag{GroundSpecies::ravager, 0x2f7},
    GroundFallTag{GroundSpecies::illusioner, 0x2b2},
    GroundFallTag{GroundSpecies::wolf, 0x83f},
    GroundFallTag{GroundSpecies::ocelot, 0x864},
    GroundFallTag{GroundSpecies::turtle, 0x887},
    GroundFallTag{GroundSpecies::squid, 0x899},
    GroundFallTag{GroundSpecies::glow_squid, 0x89e},
    GroundFallTag{GroundSpecies::dolphin, 0x8aa},
    GroundFallTag{GroundSpecies::axolotl, 0x8ad},
    GroundFallTag{GroundSpecies::frog, 0x8b3},
    GroundFallTag{GroundSpecies::tadpole, 0x8b4},
    GroundFallTag{GroundSpecies::armadillo, 0x8cb},
    GroundFallTag{GroundSpecies::goat, 0x8cc},
    GroundFallTag{GroundSpecies::panda, 0x8d2},
    GroundFallTag{GroundSpecies::fox, 0x8d5},
    GroundFallTag{GroundSpecies::rabbit, 0x8e1},
    GroundFallTag{GroundSpecies::polar_bear, 0x8f8},
    GroundFallTag{GroundSpecies::mooshroom, 0x90b},
    GroundFallTag{GroundSpecies::sniffer, 0x915},
    GroundFallTag{GroundSpecies::wandering_trader, 0x926},
    GroundFallTag{GroundSpecies::giant, 0x939},
    GroundFallTag{GroundSpecies::creaking, 0x94d},
    GroundFallTag{GroundSpecies::snow_golem, 0x29d},
    GroundFallTag{GroundSpecies::guardian, 0x28e},
    GroundFallTag{GroundSpecies::elder_guardian, 0x1f3},
    GroundFallTag{GroundSpecies::slime, 0x23},
    GroundFallTag{GroundSpecies::slime, 0x5c, true},
    GroundFallTag{GroundSpecies::magma_cube, 0x16},
    GroundFallTag{GroundSpecies::magma_cube, 0x69, true}
};

[[nodiscard]] constexpr GroundSpecies ground_fall_species(std::uint64_t after) noexcept {
    const auto code = (after & ground_fall_signature) >> 34;
    for (const auto& tag : ground_fall_tags) if (code == tag.code) return tag.species;
    return {};
}

[[nodiscard]] constexpr bool small_slime_fall(std::uint64_t after) noexcept {
    const auto code = (after & ground_fall_signature) >> 34;
    for (const auto& tag : ground_fall_tags) if (code == tag.code) return tag.small;
    return false;
}

[[nodiscard]] inline std::uint64_t encode_ground_fall(GroundSpecies species, float hp, bool silent,
                                                       std::uint8_t resistance = 0, bool small = false) noexcept {
    std::uint64_t signature{};
    for (const auto& tag : ground_fall_tags)
        if (species == tag.species && small == tag.small) signature = tag.code;
    if (!signature) return UINT64_MAX;
    const auto life = encode_ground_health(species, hp);
    if (life == UINT64_MAX || (resistance && (resistance < 4 || !(hp > 0)))) return UINT64_MAX;
    return life | hostile_fall | (signature << 34) |
           (silent ? ground_fall_silent : 0) |
           (resistance ? resisted_fall | (std::uint64_t{resistance} << 48) : 0);
}

// These signatures have Hamming distance at least three from every
// ground mob signature. They use the original twenty-point health cap.
inline constexpr std::uint64_t husk_fall = 0x0dULL << 34;
inline constexpr std::uint64_t wither_skeleton_fall = 0x72ULL << 34;
// The old fall record, both undead tags and every ground tag share
// signature field. Keep malformed one- and two-bit changes invalid.
static_assert([] {
    std::array<std::uint64_t, ground_fall_tags.size() + 3> codes{0, husk_fall, wither_skeleton_fall};
    for (std::size_t n = 0; n < ground_fall_tags.size(); ++n) {
        const auto& t = ground_fall_tags[n];
        if (std::popcount(t.code & 127U) < 3 || (t.code & ~0xbffU) || (t.small && !slime_species(t.species))) return false;
        for (std::size_t i = 0; i < n; ++i)
            if (t.species == ground_fall_tags[i].species && t.small == ground_fall_tags[i].small) return false;
        codes[n + 3] = std::uint64_t{t.code} << 34;
    }
    for (std::size_t i = 1; i < codes.size(); ++i) {
        if (codes[i] & ~ground_fall_signature) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (std::popcount(codes[i] ^ codes[j]) < 3) return false;
    }
    return true;
}());

[[nodiscard]] constexpr bool variant_fall(std::uint64_t after) noexcept {
    const auto code = after & ground_fall_signature;
    return code == husk_fall || code == wither_skeleton_fall;
}

[[nodiscard]] inline std::uint64_t encode_variant_fall(float hp, bool archer, bool baby,
                                                       std::uint8_t resistance = 0) noexcept {
    const auto life = encode_hostile_health(hp);
    if (life == UINT64_MAX || (archer && baby) || (resistance && (resistance < 4 || !(hp > 0)))) return UINT64_MAX;
    return life | hostile_fall | (archer ? wither_skeleton_fall : husk_fall) | (baby ? hostile_baby : 0ULL) |
           (resistance ? resisted_fall | (std::uint64_t{resistance} << 48) : 0);
}

[[nodiscard]] inline std::optional<float> read_hostile_fall_health(std::uint64_t after, std::uint64_t before) noexcept {
    if (!(after & hostile_fall)) return std::nullopt;
    if (variant_fall(after)) {
        const auto life = read_hostile_health(before);
        const auto left = read_hostile_health(after & ((1ULL << 33) - 1));
        if (!life || !left || ((after & resisted_fall) ? *life != *left : *life <= *left)) return std::nullopt;
        const auto arch = (after & ground_fall_mask) == wither_skeleton_fall;
        const auto amplifier = static_cast<std::uint8_t>(after >> 48);
        if ((after & ~hostile_undead_silent) != encode_variant_fall(*left, arch, after & hostile_baby, amplifier))
            return std::nullopt;
        return left;
    }
    if (after & ground_fall_mask) {
        const auto species = ground_fall_species(after);
        const auto life = read_ground_health(species, before);
        const auto left = read_ground_health(species, after & ((1ULL << 33) - 1));
        // The shell of an armadillo or the armor of a wolf can take the whole fall.
        if (!life || !*life || !left || ((after & resisted_fall) ? *life != *left : *life < *left)) return std::nullopt;
        const auto amplifier = static_cast<std::uint8_t>(after >> 48);
        if (after != encode_ground_fall(species, *left, (after & ground_fall_silent) != 0, amplifier, small_slime_fall(after))) return std::nullopt;
        return left;
    }
    if (after & hostile_spider) {
        const bool cave = after & hostile_cave_spider;
        const auto read = [&](std::uint64_t bits) {
            return cave ? health_detail::read<12>(bits) : health_detail::read<16>(bits);
        };
        const auto life = read(before), left = read(after & ((std::uint64_t{1} << 33) - 1));
        if (!life || !left ||
            ((after & resisted_fall) ? *life != *left : *life <= *left)) return std::nullopt;
        const auto amplifier = static_cast<std::uint8_t>(after >> 48);
        if (after != encode_spider_fall(*left, cave, (after & hostile_spider_silent) != 0, amplifier))
            return std::nullopt;
        return left;
    }
    if (after & hostile_creeper) {
        const auto life = read_hostile_health(before);
        const auto left = read_hostile_health(after & ((std::uint64_t{1} << 33) - 1));
        if (!life || !left || ((after & resisted_fall) ? *life != *left : *life <= *left)) return std::nullopt;
        const auto amplifier = static_cast<std::uint8_t>(after >> 48);
        if (after != encode_creeper_fall(*left, (after & hostile_creeper_silent) != 0, amplifier)) return std::nullopt;
        return left;
    }
    // Both resisted and ordinary undead landings can be silent.
    after &= ~hostile_undead_silent;
    if ((after & hostile_zombified_piglin) && (after & (hostile_drowned | hostile_skeleton_mask))) return std::nullopt;
    if ((after & hostile_submerged) && !(after & hostile_drowned)) return std::nullopt;
    if ((after & hostile_skeleton_mask) && (after & (hostile_baby | hostile_drowned))) return std::nullopt;
    const auto life = read_hostile_health(before);
    if (after & resisted_fall) {
        const auto amplifier = static_cast<std::uint8_t>(after >> 48);
        if (!life || !*life || amplifier < 4) return std::nullopt;
        const auto expected = after & hostile_undead_resistance ?
            encode_resisted_undead_fall(*life, (after & hostile_baby) != 0, (after & hostile_drowned) != 0,
                                        (after & hostile_submerged) != 0, hostile_fall_species(after), amplifier) :
            encode_resisted_piglin_fall(*life, (after & hostile_baby) != 0, amplifier);
        if (after != expected) return std::nullopt;
        return life;
    }
    const auto left = read_hostile_health(after & ~(hostile_fall | hostile_baby | hostile_drowned | hostile_submerged |
                                                       hostile_skeleton_mask | hostile_zombified_piglin));
    return life && left && *left < *life ? left : std::nullopt;
}

[[nodiscard]] inline std::uint64_t encode_resisted_fall(float hp, std::uint8_t amplifier) noexcept {
    if (amplifier < 4 || !(hp > 0)) return UINT64_MAX;
    return resisted_fall | (std::uint64_t{amplifier} << 48) | encode_animal_health(hp);
}

[[nodiscard]] inline std::optional<float> read_fall_health(std::uint64_t after, std::uint64_t before) noexcept {
    const auto life = read_animal_health(before);
    if (!life || !*life) return std::nullopt;
    if (after & resisted_fall) {
        const auto level = static_cast<std::uint8_t>(after >> 48);
        if (level < 4 || after != encode_resisted_fall(*life, level)) return std::nullopt;
        return life;
    }
    const auto left = read_animal_health(after);
    return left && *left < *life ? left : std::nullopt;
}

} // namespace circuit::contracts

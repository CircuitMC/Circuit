// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit::contracts {

// These species use distinct summon tags. Their local identifiers never
// replace an actor kind, a spawner code or a protocol registry entry.
enum class GroundSpecies : std::uint8_t { silverfish = 1, iron_golem = 2, slime = 3, magma_cube = 4, enderman = 5, warden = 6,
                                          blaze = 7, ghast = 8, witch = 9, cat = 10, breeze = 11,
                                          villager = 12, zombie_villager = 13,
                                          horse = 14, armor_stand = 15, camel = 16, allay = 17,
                                          hoglin = 18, piglin = 19, piglin_brute = 20, zoglin = 21, strider = 22,
                                          donkey = 23, mule = 24, skeleton_horse = 25, zombie_horse = 26,
                                          llama = 27, trader_llama = 28, happy_ghast = 29,
                                          pillager = 30, vindicator = 31, evoker = 32, ravager = 33,
                                          vex = 34, illusioner = 35,
                                          wither = 36, snow_golem = 37, shulker = 38, guardian = 39, elder_guardian = 40, phantom = 41,
    bat = 42, parrot = 43, wolf = 44, ocelot = 45,
    turtle = 46, squid = 47, glow_squid = 48, dolphin = 49,
    axolotl = 50, frog = 51, tadpole = 52, bee = 53,
    armadillo = 54, goat = 55, panda = 56, fox = 57,
    rabbit = 58, polar_bear = 59, mooshroom = 60, sniffer = 61,
    wandering_trader = 62, giant = 63, creaking = 64 };

[[nodiscard]] constexpr bool raider_species(GroundSpecies type) noexcept {
    return (type >= GroundSpecies::pillager && type <= GroundSpecies::ravager) ||
           type == GroundSpecies::illusioner;
}

[[nodiscard]] constexpr bool llama_species(GroundSpecies s) noexcept {
    return s == GroundSpecies::llama || s == GroundSpecies::trader_llama;
}
[[nodiscard]] constexpr bool pack_species(GroundSpecies s) noexcept {
    return s == GroundSpecies::donkey || s == GroundSpecies::mule || llama_species(s);
}
[[nodiscard]] constexpr bool undead_mount(GroundSpecies s) noexcept {
    return s == GroundSpecies::skeleton_horse || s == GroundSpecies::zombie_horse;
}
[[nodiscard]] constexpr bool horse_family(GroundSpecies s) noexcept {
    return s == GroundSpecies::horse || pack_species(s) || undead_mount(s);
}

[[nodiscard]] constexpr bool slime_species(GroundSpecies species) noexcept {
    return species == GroundSpecies::slime || species == GroundSpecies::magma_cube;
}

[[nodiscard]] constexpr bool airborne_species(GroundSpecies species) noexcept {
    return species == GroundSpecies::blaze || species == GroundSpecies::ghast;
}

[[nodiscard]] constexpr bool resident_species(GroundSpecies species) noexcept {
    return species == GroundSpecies::witch || species == GroundSpecies::cat;
}

// These species have an explicit local id in their hit record. Neither
// their replay tags nor their active payloads need to share one layout.
[[nodiscard]] constexpr bool coded_species(GroundSpecies species) noexcept {
    return species >= GroundSpecies::villager && species <= GroundSpecies::creaking;
}

[[nodiscard]] constexpr bool wild_species(GroundSpecies type) noexcept {
    return type >= GroundSpecies::bat && type <= GroundSpecies::wandering_trader;
}
[[nodiscard]] constexpr bool wild_age(GroundSpecies type) noexcept {
    return wild_species(type) && type != GroundSpecies::bat && type != GroundSpecies::wandering_trader;
}
[[nodiscard]] constexpr bool wild_love(GroundSpecies type) noexcept {
    using enum GroundSpecies;
    return wild_age(type) && type != squid && type != glow_squid && type != dolphin && type != tadpole;
}

[[nodiscard]] constexpr bool equipped_species(GroundSpecies species) noexcept {
    return species >= GroundSpecies::horse && species <= GroundSpecies::creaking;
}

// Fixed-size species do not carry a multiplier.
[[nodiscard]] constexpr float ground_max_health(GroundSpecies species, std::uint8_t size = 0) noexcept {
    if (size && !slime_species(species)) return 0.f;
    switch (species) {
    case GroundSpecies::silverfish: return 8.f;
    case GroundSpecies::iron_golem: return 100.f;
    case GroundSpecies::enderman: return 40.f;
    case GroundSpecies::blaze: return 20.f;
    case GroundSpecies::ghast: return 10.f;
    case GroundSpecies::witch: return 26.f;
    case GroundSpecies::cat: return 10.f;
    case GroundSpecies::breeze: return 30.f;
    case GroundSpecies::villager: case GroundSpecies::zombie_villager: return 20.f;
    case GroundSpecies::donkey: case GroundSpecies::mule:
    case GroundSpecies::skeleton_horse: case GroundSpecies::zombie_horse:
    case GroundSpecies::llama: case GroundSpecies::trader_llama:
    case GroundSpecies::horse: return 1024.f;
    case GroundSpecies::giant: return 100.f;
    case GroundSpecies::creaking: return 1.f;
    case GroundSpecies::bat: return 6.f;
    case GroundSpecies::parrot: return 6.f;
    case GroundSpecies::wolf: return 40.f;
    case GroundSpecies::ocelot: return 10.f;
    case GroundSpecies::turtle: return 30.f;
    case GroundSpecies::squid: return 10.f;
    case GroundSpecies::glow_squid: return 10.f;
    case GroundSpecies::dolphin: return 10.f;
    case GroundSpecies::axolotl: return 14.f;
    case GroundSpecies::frog: return 10.f;
    case GroundSpecies::tadpole: return 6.f;
    case GroundSpecies::bee: return 10.f;
    case GroundSpecies::armadillo: return 12.f;
    case GroundSpecies::goat: return 10.f;
    case GroundSpecies::panda: return 20.f;
    case GroundSpecies::fox: return 10.f;
    case GroundSpecies::rabbit: return 3.f;
    case GroundSpecies::polar_bear: return 30.f;
    case GroundSpecies::mooshroom: return 10.f;
    case GroundSpecies::sniffer: return 14.f;
    case GroundSpecies::wandering_trader: return 20.f;
    case GroundSpecies::wither: return 300.f;
    case GroundSpecies::snow_golem: return 4.f;
    case GroundSpecies::shulker: return 30.f;
    case GroundSpecies::guardian: return 30.f;
    case GroundSpecies::elder_guardian: return 80.f;
    case GroundSpecies::phantom: return 20.f;
    case GroundSpecies::pillager: return 24.f;
    case GroundSpecies::vindicator: return 24.f;
    case GroundSpecies::evoker: return 24.f;
    case GroundSpecies::ravager: return 100.f;
    case GroundSpecies::vex: return 14.f;
    case GroundSpecies::illusioner: return 32.f;
    case GroundSpecies::armor_stand: return 20.f;
    case GroundSpecies::camel: return 32.f;
    case GroundSpecies::allay: return 20.f;
    case GroundSpecies::hoglin: return 40.f;
    case GroundSpecies::piglin: return 16.f;
    case GroundSpecies::piglin_brute: return 50.f;
    case GroundSpecies::zoglin: return 40.f;
    case GroundSpecies::strider: case GroundSpecies::happy_ghast: return 20.f;
    case GroundSpecies::warden: return 500.f;
    case GroundSpecies::slime: case GroundSpecies::magma_cube:
        if (size && size <= 127) return size >= 32 ? 1024.f : static_cast<float>(size * size);
        break;
    }
    return 0.f;
}

} // namespace circuit::contracts

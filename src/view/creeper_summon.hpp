// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::server { class Wire; }

namespace circuit::view {

[[nodiscard]] constexpr bool creeper_type(std::string_view name) {
    return name == "creeper" || name == "minecraft:creeper";
}

[[nodiscard]] constexpr std::optional<contracts::GroundSpecies> ground_mob_type(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    if (name == "horse") return contracts::GroundSpecies::horse;
    if (name == "armor_stand") return contracts::GroundSpecies::armor_stand;
    if (name == "camel") return contracts::GroundSpecies::camel;
    if (name == "allay") return contracts::GroundSpecies::allay;
    if (name == "hoglin") return contracts::GroundSpecies::hoglin;
    if (name == "piglin") return contracts::GroundSpecies::piglin;
    if (name == "piglin_brute") return contracts::GroundSpecies::piglin_brute;
    if (name == "zoglin") return contracts::GroundSpecies::zoglin;
    if (name == "strider") return contracts::GroundSpecies::strider;
    if (name == "donkey") return contracts::GroundSpecies::donkey;
    if (name == "mule") return contracts::GroundSpecies::mule;
    if (name == "skeleton_horse") return contracts::GroundSpecies::skeleton_horse;
    if (name == "zombie_horse") return contracts::GroundSpecies::zombie_horse;
    if (name == "llama") return contracts::GroundSpecies::llama;
    if (name == "trader_llama") return contracts::GroundSpecies::trader_llama;
    if (name == "happy_ghast") return contracts::GroundSpecies::happy_ghast;
    if (name == "bat") return contracts::GroundSpecies::bat;
    if (name == "parrot") return contracts::GroundSpecies::parrot;
    if (name == "wolf") return contracts::GroundSpecies::wolf;
    if (name == "ocelot") return contracts::GroundSpecies::ocelot;
    if (name == "turtle") return contracts::GroundSpecies::turtle;
    if (name == "squid") return contracts::GroundSpecies::squid;
    if (name == "glow_squid") return contracts::GroundSpecies::glow_squid;
    if (name == "dolphin") return contracts::GroundSpecies::dolphin;
    if (name == "axolotl") return contracts::GroundSpecies::axolotl;
    if (name == "frog") return contracts::GroundSpecies::frog;
    if (name == "tadpole") return contracts::GroundSpecies::tadpole;
    if (name == "bee") return contracts::GroundSpecies::bee;
    if (name == "armadillo") return contracts::GroundSpecies::armadillo;
    if (name == "goat") return contracts::GroundSpecies::goat;
    if (name == "panda") return contracts::GroundSpecies::panda;
    if (name == "fox") return contracts::GroundSpecies::fox;
    if (name == "rabbit") return contracts::GroundSpecies::rabbit;
    if (name == "polar_bear") return contracts::GroundSpecies::polar_bear;
    if (name == "mooshroom") return contracts::GroundSpecies::mooshroom;
    if (name == "sniffer") return contracts::GroundSpecies::sniffer;
    if (name == "wandering_trader") return contracts::GroundSpecies::wandering_trader;
    if (name == "wither") return contracts::GroundSpecies::wither;
    if (name == "snow_golem") return contracts::GroundSpecies::snow_golem;
    if (name == "shulker") return contracts::GroundSpecies::shulker;
    if (name == "guardian") return contracts::GroundSpecies::guardian;
    if (name == "elder_guardian") return contracts::GroundSpecies::elder_guardian;
    if (name == "phantom") return contracts::GroundSpecies::phantom;
    if (name == "giant") return contracts::GroundSpecies::giant;
    if (name == "creaking") return contracts::GroundSpecies::creaking;
    if (name == "pillager") return contracts::GroundSpecies::pillager;
    if (name == "vindicator") return contracts::GroundSpecies::vindicator;
    if (name == "evoker") return contracts::GroundSpecies::evoker;
    if (name == "ravager") return contracts::GroundSpecies::ravager;
    if (name == "vex") return contracts::GroundSpecies::vex;
    if (name == "illusioner") return contracts::GroundSpecies::illusioner;
    if (name == "breeze") return contracts::GroundSpecies::breeze;
    if (name == "witch") return contracts::GroundSpecies::witch;
    if (name == "cat") return contracts::GroundSpecies::cat;
    if (name == "blaze") return contracts::GroundSpecies::blaze;
    if (name == "ghast") return contracts::GroundSpecies::ghast;
    if (name == "warden") return contracts::GroundSpecies::warden;
    if (name == "enderman") return contracts::GroundSpecies::enderman;
    if (name == "silverfish") return contracts::GroundSpecies::silverfish;
    if (name == "iron_golem") return contracts::GroundSpecies::iron_golem;
    if (name == "slime") return contracts::GroundSpecies::slime;
    if (name == "magma_cube") return contracts::GroundSpecies::magma_cube;
    return {};
}

[[nodiscard]] std::expected<contracts::SpawnGroundMob, std::string_view> ground_mob_summon(
    const contracts::VersionBundle&, const server::Wire&, contracts::DimensionId,
    contracts::Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal,
    contracts::GroundSpecies);

[[nodiscard]] constexpr bool spider_type(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    return name == "spider" || name == "cave_spider";
}

[[nodiscard]] std::expected<contracts::SpawnSpider, std::string_view> spider_summon(
    const contracts::VersionBundle&, const server::Wire&, contracts::DimensionId,
    contracts::Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal, bool cave);

[[nodiscard]] std::expected<contracts::SpawnCreeper, std::string_view> creeper_summon(
    const contracts::VersionBundle&, const server::Wire&, contracts::DimensionId,
    contracts::Vec3 source, std::span<const std::string_view> coordinates, std::string_view literal);

} // namespace circuit::view

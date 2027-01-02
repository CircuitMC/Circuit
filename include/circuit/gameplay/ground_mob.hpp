// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/mob_types.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <array>
#include <cstdint>
#include <string_view>

namespace circuit::gameplay {

// Species sharing movement and damage dispatch. EntityKind is
// the stable simulation identity. Client registry ids, replay tags and
// spawner target codes have independent orderings.
[[nodiscard]] constexpr contracts::GroundSpecies ground_species(EntityKind kind) noexcept {
    if (kind == EntityKind::horse) return contracts::GroundSpecies::horse;
    if (kind == EntityKind::armor_stand) return contracts::GroundSpecies::armor_stand;
    if (kind == EntityKind::camel) return contracts::GroundSpecies::camel;
    if (kind == EntityKind::allay) return contracts::GroundSpecies::allay;
    if (kind == EntityKind::hoglin) return contracts::GroundSpecies::hoglin;
    if (kind == EntityKind::piglin) return contracts::GroundSpecies::piglin;
    if (kind == EntityKind::piglin_brute) return contracts::GroundSpecies::piglin_brute;
    if (kind == EntityKind::strider) return contracts::GroundSpecies::strider;
    if (kind == EntityKind::donkey) return contracts::GroundSpecies::donkey;
    if (kind == EntityKind::mule) return contracts::GroundSpecies::mule;
    if (kind == EntityKind::skeleton_horse) return contracts::GroundSpecies::skeleton_horse;
    if (kind == EntityKind::zombie_horse) return contracts::GroundSpecies::zombie_horse;
    if (kind == EntityKind::llama) return contracts::GroundSpecies::llama;
    if (kind == EntityKind::trader_llama) return contracts::GroundSpecies::trader_llama;
    if (kind == EntityKind::happy_ghast) return contracts::GroundSpecies::happy_ghast;
    if (kind == EntityKind::giant) return contracts::GroundSpecies::giant;
    if (kind == EntityKind::creaking) return contracts::GroundSpecies::creaking;
    if (kind == EntityKind::bat) return contracts::GroundSpecies::bat;
    if (kind == EntityKind::parrot) return contracts::GroundSpecies::parrot;
    if (kind == EntityKind::wolf) return contracts::GroundSpecies::wolf;
    if (kind == EntityKind::ocelot) return contracts::GroundSpecies::ocelot;
    if (kind == EntityKind::turtle) return contracts::GroundSpecies::turtle;
    if (kind == EntityKind::squid) return contracts::GroundSpecies::squid;
    if (kind == EntityKind::glow_squid) return contracts::GroundSpecies::glow_squid;
    if (kind == EntityKind::dolphin) return contracts::GroundSpecies::dolphin;
    if (kind == EntityKind::axolotl) return contracts::GroundSpecies::axolotl;
    if (kind == EntityKind::frog) return contracts::GroundSpecies::frog;
    if (kind == EntityKind::tadpole) return contracts::GroundSpecies::tadpole;
    if (kind == EntityKind::bee) return contracts::GroundSpecies::bee;
    if (kind == EntityKind::armadillo) return contracts::GroundSpecies::armadillo;
    if (kind == EntityKind::goat) return contracts::GroundSpecies::goat;
    if (kind == EntityKind::panda) return contracts::GroundSpecies::panda;
    if (kind == EntityKind::fox) return contracts::GroundSpecies::fox;
    if (kind == EntityKind::rabbit) return contracts::GroundSpecies::rabbit;
    if (kind == EntityKind::polar_bear) return contracts::GroundSpecies::polar_bear;
    if (kind == EntityKind::mooshroom) return contracts::GroundSpecies::mooshroom;
    if (kind == EntityKind::sniffer) return contracts::GroundSpecies::sniffer;
    if (kind == EntityKind::wandering_trader) return contracts::GroundSpecies::wandering_trader;
    if (kind == EntityKind::wither) return contracts::GroundSpecies::wither;
    if (kind == EntityKind::snow_golem) return contracts::GroundSpecies::snow_golem;
    if (kind == EntityKind::shulker) return contracts::GroundSpecies::shulker;
    if (kind == EntityKind::guardian) return contracts::GroundSpecies::guardian;
    if (kind == EntityKind::elder_guardian) return contracts::GroundSpecies::elder_guardian;
    if (kind == EntityKind::phantom) return contracts::GroundSpecies::phantom;
    if (kind == EntityKind::pillager) return contracts::GroundSpecies::pillager;
    if (kind == EntityKind::vindicator) return contracts::GroundSpecies::vindicator;
    if (kind == EntityKind::evoker) return contracts::GroundSpecies::evoker;
    if (kind == EntityKind::ravager) return contracts::GroundSpecies::ravager;
    if (kind == EntityKind::vex) return contracts::GroundSpecies::vex;
    if (kind == EntityKind::illusioner) return contracts::GroundSpecies::illusioner;
    if (kind == EntityKind::zoglin) return contracts::GroundSpecies::zoglin;
    if (kind == EntityKind::villager) return contracts::GroundSpecies::villager;
    if (kind == EntityKind::zombie_villager) return contracts::GroundSpecies::zombie_villager;
    if (kind == EntityKind::cat) return contracts::GroundSpecies::cat;
    if (kind == EntityKind::breeze) return contracts::GroundSpecies::breeze;
    if (kind == EntityKind::witch) return contracts::GroundSpecies::witch;
    if (kind == EntityKind::blaze) return contracts::GroundSpecies::blaze;
    if (kind == EntityKind::ghast) return contracts::GroundSpecies::ghast;
    if (kind == EntityKind::warden) return contracts::GroundSpecies::warden;
    if (kind == EntityKind::enderman) return contracts::GroundSpecies::enderman;
    if (kind == EntityKind::silverfish) return contracts::GroundSpecies::silverfish;
    if (kind == EntityKind::iron_golem) return contracts::GroundSpecies::iron_golem;
    if (kind == EntityKind::slime) return contracts::GroundSpecies::slime;
    if (kind == EntityKind::magma_cube) return contracts::GroundSpecies::magma_cube;
    return {};
}

[[nodiscard]] constexpr EntityKind equipped_entity(contracts::GroundSpecies species) noexcept {
    if (species == contracts::GroundSpecies::giant) return EntityKind::giant;
    if (species == contracts::GroundSpecies::creaking) return EntityKind::creaking;
    if (contracts::wild_species(species))
        return static_cast<EntityKind>(std::to_underlying(EntityKind::bat) + std::to_underlying(species) -
                                       std::to_underlying(contracts::GroundSpecies::bat));
    if (species >= contracts::GroundSpecies::wither && contracts::equipped_species(species))
        return static_cast<EntityKind>(std::to_underlying(EntityKind::wither) + std::to_underlying(species) -
                                       std::to_underlying(contracts::GroundSpecies::wither));
    if (species >= contracts::GroundSpecies::happy_ghast && contracts::equipped_species(species))
        return static_cast<EntityKind>(static_cast<unsigned>(EntityKind::happy_ghast) +
                                       static_cast<unsigned>(species) -
                                       static_cast<unsigned>(contracts::GroundSpecies::happy_ghast));
    if (!contracts::equipped_species(species)) return {};
    return static_cast<EntityKind>(static_cast<unsigned>(EntityKind::horse) + static_cast<unsigned>(species) -
                                   static_cast<unsigned>(contracts::GroundSpecies::horse));
}

[[nodiscard]] inline bool protected_helper(const Entity& e, contracts::PlayerKey player) {
    return e.kind == EntityKind::allay && player != contracts::PlayerKey{} &&
           std::get<contracts::AllayData>(e.mob().equipped().profile.data).liked_player == player;
}

[[nodiscard]] inline bool young_equipped(const Entity& e) {
    const auto& p = e.mob().equipped().profile;
    const auto* stand = std::get_if<contracts::StandData>(&p.data);
    return stand ? stand->small : p.young();
}

[[nodiscard]] constexpr float horse_armor(std::uint16_t item) noexcept {
    switch (item) {
    case items::leather_horse_armor: return 3.f;
    case items::iron_horse_armor: return 5.f;
    case items::golden_horse_armor: return 7.f;
    case items::diamond_horse_armor: return 11.f;
    default: return 0.f;
    }
}

struct GroundMobProfile {
    EntityKind kind;
    std::string_view type;
    std::uint16_t egg;
    float width, height, eyes;
    float health, speed, attack;
    double follow;
    float step_height{.6f}, knockback_resistance{};
};

inline constexpr std::array ground_mobs{
    GroundMobProfile{EntityKind::horse, "minecraft:horse", items::horse_spawn_egg,
                     1.3964844f, 1.6f, 1.52f, 53.f, .225f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::armor_stand, "minecraft:armor_stand", 0,
                     .5f, 1.975f, 1.7775f, 20.f, .7f, 0.f, 0., 0.f},
    GroundMobProfile{EntityKind::camel, "minecraft:camel", items::camel_spawn_egg,
                     1.7f, 2.375f, 2.275f, 32.f, .09f, 0.f, 16., 1.5f},
    GroundMobProfile{EntityKind::allay, "minecraft:allay", items::allay_spawn_egg,
                     .35f, .6f, .36f, 20.f, .1f, 2.f, 16.},
    GroundMobProfile{EntityKind::hoglin, "minecraft:hoglin", items::hoglin_spawn_egg,
                     1.3964844f, 1.4f, 1.19f, 40.f, .3f, 6.f, 16., .6f, .6f},
    GroundMobProfile{EntityKind::piglin, "minecraft:piglin", items::piglin_spawn_egg,
                     .6f, 1.95f, 1.79f, 16.f, .35f, 5.f, 16.},
    GroundMobProfile{EntityKind::piglin_brute, "minecraft:piglin_brute", items::piglin_brute_spawn_egg,
                     .6f, 1.95f, 1.79f, 50.f, .35f, 7.f, 12.},
    GroundMobProfile{EntityKind::donkey, "minecraft:donkey", items::donkey_spawn_egg,
                     1.3964844f, 1.5f, 1.425f, 53.f, .175f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::mule, "minecraft:mule", items::mule_spawn_egg,
                     1.3964844f, 1.6f, 1.52f, 53.f, .175f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::skeleton_horse, "minecraft:skeleton_horse", items::skeleton_horse_spawn_egg,
                     1.3964844f, 1.6f, 1.52f, 15.f, .2f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::zombie_horse, "minecraft:zombie_horse", items::zombie_horse_spawn_egg,
                     1.3964844f, 1.6f, 1.52f, 15.f, .2f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::llama, "minecraft:llama", items::llama_spawn_egg,
                     .9f, 1.87f, 1.7765f, 53.f, .175f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::happy_ghast, "minecraft:happy_ghast", items::happy_ghast_spawn_egg,
                     4.f, 4.f, 2.6f, 20.f, .05f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::trader_llama, "minecraft:trader_llama", items::trader_llama_spawn_egg,
                     .9f, 1.87f, 1.7765f, 53.f, .175f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::pillager, "minecraft:pillager", items::pillager_spawn_egg,
                     .6f, 1.95f, 1.6575f, 24.f, .35f, 5.f, 32.},
    GroundMobProfile{EntityKind::vindicator, "minecraft:vindicator", items::vindicator_spawn_egg,
                     .6f, 1.95f, 1.6575f, 24.f, .35f, 5.f, 12.},
    GroundMobProfile{EntityKind::evoker, "minecraft:evoker", items::evoker_spawn_egg,
                     .6f, 1.95f, 1.6575f, 24.f, .5f, 2.f, 12.},
    GroundMobProfile{EntityKind::ravager, "minecraft:ravager", items::ravager_spawn_egg,
                     1.95f, 2.2f, 1.8700001f, 100.f, .3f, 12.f, 32., 1.f, .75f},
    GroundMobProfile{EntityKind::vex, "minecraft:vex", items::vex_spawn_egg,
                     .4f, .8f, .51875f, 14.f, .7f, 4.f, 16.},
    GroundMobProfile{EntityKind::illusioner, "minecraft:illusioner", 0,
                     .6f, 1.95f, 1.6575f, 32.f, .5f, 2.f, 18.},
    GroundMobProfile{EntityKind::wither, "minecraft:wither", items::wither_spawn_egg,
                     .9f, 3.5f, .85f * 3.5f, 300.f, .6f, 2.f, 40.},
    GroundMobProfile{EntityKind::snow_golem, "minecraft:snow_golem", items::snow_golem_spawn_egg,
                     .7f, 1.9f, 1.7f, 4.f, .2f, 0.f, 16.},
    GroundMobProfile{EntityKind::shulker, "minecraft:shulker", items::shulker_spawn_egg,
                     1.f, 1.f, .5f, 30.f, .7f, 0.f, 16.},
    GroundMobProfile{EntityKind::guardian, "minecraft:guardian", items::guardian_spawn_egg,
                     .85f, .85f, .425f, 30.f, .5f, 6.f, 16.},
    GroundMobProfile{EntityKind::elder_guardian, "minecraft:elder_guardian", items::elder_guardian_spawn_egg,
                     1.9975f, 1.9975f, .99875f, 80.f, .3f, 8.f, 16.},
    GroundMobProfile{EntityKind::phantom, "minecraft:phantom", items::phantom_spawn_egg,
                     .9f, .5f, .175f, 20.f, .7f, 2.f, 16.},
    GroundMobProfile{EntityKind::bat, "minecraft:bat", items::bat_spawn_egg,
                     0.5f, 0.9f, 0.45f, 6.f, 0.7f, 0.f, 16.},
    GroundMobProfile{EntityKind::parrot, "minecraft:parrot", items::parrot_spawn_egg,
                     0.5f, 0.9f, 0.54f, 6.f, 0.2f, 3.f, 16.},
    GroundMobProfile{EntityKind::wolf, "minecraft:wolf", items::wolf_spawn_egg,
                     0.6f, 0.85f, 0.68f, 8.f, 0.3f, 4.f, 16.},
    GroundMobProfile{EntityKind::ocelot, "minecraft:ocelot", items::ocelot_spawn_egg,
                     0.6f, 0.7f, 0.595f, 10.f, 0.3f, 3.f, 16.},
    GroundMobProfile{EntityKind::turtle, "minecraft:turtle", items::turtle_spawn_egg,
                     1.2f, 0.4f, 0.34f, 30.f, 0.25f, 0.f, 16., 1.f},
    GroundMobProfile{EntityKind::squid, "minecraft:squid", items::squid_spawn_egg,
                     0.8f, 0.8f, 0.4f, 10.f, 0.7f, 0.f, 16.},
    GroundMobProfile{EntityKind::glow_squid, "minecraft:glow_squid", items::glow_squid_spawn_egg,
                     0.8f, 0.8f, 0.4f, 10.f, 0.7f, 0.f, 16.},
    GroundMobProfile{EntityKind::dolphin, "minecraft:dolphin", items::dolphin_spawn_egg,
                     0.9f, 0.6f, 0.3f, 10.f, 1.2f, 3.f, 16.},
    GroundMobProfile{EntityKind::axolotl, "minecraft:axolotl", items::axolotl_spawn_egg,
                     0.75f, 0.42f, 0.2751f, 14.f, 1.f, 2.f, 16.},
    GroundMobProfile{EntityKind::frog, "minecraft:frog", items::frog_spawn_egg,
                     0.5f, 0.5f, 0.425f, 10.f, 1.f, 10.f, 16.},
    GroundMobProfile{EntityKind::tadpole, "minecraft:tadpole", items::tadpole_spawn_egg,
                     0.4f, 0.3f, 0.195f, 6.f, 1.f, 0.f, 16.},
    GroundMobProfile{EntityKind::bee, "minecraft:bee", items::bee_spawn_egg,
                     0.7f, 0.6f, 0.3f, 10.f, 0.3f, 2.f, 16.},
    GroundMobProfile{EntityKind::armadillo, "minecraft:armadillo", items::armadillo_spawn_egg,
                     0.7f, 0.65f, 0.26f, 12.f, 0.14f, 0.f, 16.},
    GroundMobProfile{EntityKind::goat, "minecraft:goat", items::goat_spawn_egg,
                     0.9f, 1.3f, 1.105f, 10.f, 0.2f, 2.f, 16.},
    GroundMobProfile{EntityKind::panda, "minecraft:panda", items::panda_spawn_egg,
                     1.3f, 1.25f, 1.0625f, 20.f, 0.15f, 6.f, 16.},
    GroundMobProfile{EntityKind::fox, "minecraft:fox", items::fox_spawn_egg,
                     0.6f, 0.7f, 0.4f, 10.f, 0.3f, 2.f, 32.},
    GroundMobProfile{EntityKind::rabbit, "minecraft:rabbit", items::rabbit_spawn_egg,
                     0.4f, 0.5f, 0.425f, 3.f, 0.3f, 3.f, 16.},
    GroundMobProfile{EntityKind::polar_bear, "minecraft:polar_bear", items::polar_bear_spawn_egg,
                     1.4f, 1.4f, 1.1900001f, 30.f, 0.25f, 6.f, 20.},
    GroundMobProfile{EntityKind::mooshroom, "minecraft:mooshroom", items::mooshroom_spawn_egg,
                     0.9f, 1.4f, 1.3f, 10.f, 0.2f, 0.f, 16.},
    GroundMobProfile{EntityKind::sniffer, "minecraft:sniffer", items::sniffer_spawn_egg,
                     1.9f, 1.75f, 1.05f, 14.f, 0.1f, 0.f, 16.},
    GroundMobProfile{EntityKind::wandering_trader, "minecraft:wandering_trader", items::wandering_trader_spawn_egg,
                     0.6f, 1.95f, 1.62f, 20.f, 0.7f, 0.f, 16.},
    GroundMobProfile{EntityKind::giant, "minecraft:giant", 0,
                     3.6f, 12.f, 10.44f, 100.f, .5f, 50.f, 16.},
    GroundMobProfile{EntityKind::creaking, "minecraft:creaking", items::creaking_spawn_egg,
                     .9f, 2.7f, 2.3f, 1.f, .4f, 3.f, 32., 1.0625f},
    GroundMobProfile{EntityKind::strider, "minecraft:strider", items::strider_spawn_egg,
                     .9f, 1.7f, 1.445f, 20.f, .175f, 0.f, 16.},
    GroundMobProfile{EntityKind::zoglin, "minecraft:zoglin", items::zoglin_spawn_egg,
                     1.3964844f, 1.4f, 1.19f, 40.f, .3f, 6.f, 16., .6f, .6f},
    GroundMobProfile{EntityKind::creeper, "minecraft:creeper", items::creeper_spawn_egg,
                     .6f, 1.7f, 1.445f, 20.f, .25f, 0.f, 16.},
    GroundMobProfile{EntityKind::spider, "minecraft:spider", items::spider_spawn_egg,
                     1.4f, .9f, .65f, 16.f, .3f, 2.f, 16.},
    GroundMobProfile{EntityKind::cave_spider, "minecraft:cave_spider", items::cave_spider_spawn_egg,
                     .7f, .5f, .45f, 12.f, .3f, 2.f, 16.},
    GroundMobProfile{EntityKind::cat, "minecraft:cat", items::cat_spawn_egg,
                     .6f, .7f, .35f, 10.f, .3f, 3.f, 16.},
    GroundMobProfile{EntityKind::breeze, "minecraft:breeze", items::breeze_spawn_egg,
                     .6f, 1.77f, 1.3452f, 30.f, .63f, 3.f, 24.},
    GroundMobProfile{EntityKind::villager, "minecraft:villager", items::villager_spawn_egg,
                     .6f, 1.95f, 1.62f, 20.f, .5f, 0.f, 16.},
    GroundMobProfile{EntityKind::witch, "minecraft:witch", items::witch_spawn_egg,
                     .6f, 1.95f, 1.62f, 26.f, .25f, 0.f, 16.},
    GroundMobProfile{EntityKind::blaze, "minecraft:blaze", items::blaze_spawn_egg,
                     .6f, 1.8f, 1.53f, 20.f, .23f, 6.f, 48.},
    GroundMobProfile{EntityKind::ghast, "minecraft:ghast", items::ghast_spawn_egg,
                     4.f, 4.f, 2.6f, 10.f, .7f, 0.f, 100.},
    GroundMobProfile{EntityKind::warden, "minecraft:warden", items::warden_spawn_egg,
                     .9f, 2.9f, 2.465f, 500.f, .3f, 30.f, 24., 1.f, 1.f},
    GroundMobProfile{EntityKind::enderman, "minecraft:enderman", items::enderman_spawn_egg,
                     .6f, 2.9f, 2.55f, 40.f, .3f, 7.f, 64., 1.f},
    GroundMobProfile{EntityKind::silverfish, "minecraft:silverfish", items::silverfish_spawn_egg,
                     .4f, .3f, .13f, 8.f, .25f, 1.f, 16.},
    GroundMobProfile{EntityKind::iron_golem, "minecraft:iron_golem", items::iron_golem_spawn_egg,
                     1.4f, 2.7f, 2.295f, 100.f, .25f, 15.f, 16., 1.f, 1.f},
    GroundMobProfile{EntityKind::slime, "minecraft:slime", items::slime_spawn_egg,
                     .52f, .52f, .325f, 1.f, .3f, 1.f, 16.},
    GroundMobProfile{EntityKind::magma_cube, "minecraft:magma_cube", items::magma_cube_spawn_egg,
                     .52f, .52f, .325f, 1.f, .3f, 1.f, 16.}
};

namespace detail {
inline constexpr auto ground_mob_index = []() consteval {
    std::array<std::uint8_t, entity_kind_count> by_kind{};
    for (std::size_t i = 0; i < ground_mobs.size(); ++i) {
        const auto& profile = ground_mobs[i];
        const auto key = static_cast<unsigned>(profile.kind);
        const bool stand = profile.kind == EntityKind::armor_stand;
        if (equipped_kind(profile.kind) && equipped_entity(ground_species(profile.kind)) != profile.kind)
            throw "inconsistent equipped species";
        if (!key || key >= entity_kind_count || by_kind[key] || !profile.type.starts_with("minecraft:") ||
            (!profile.egg != (stand || profile.kind == EntityKind::illusioner || profile.kind == EntityKind::giant)) || !(profile.width > 0 && profile.eyes > 0 && profile.eyes <= profile.height &&
                             profile.health > 0 && profile.speed > 0 && profile.attack >= 0 &&
                             (stand ? profile.follow == 0 && profile.step_height == 0 :
                              profile.follow > 0 && profile.step_height > 0 &&
                              profile.step_height <= (profile.kind == EntityKind::camel ? 1.5f :
                                                      profile.kind == EntityKind::creaking ? 1.0625f : 1.f)) &&
                             profile.knockback_resistance >= 0 && profile.knockback_resistance <= 1))
            throw "invalid ground mob profile";
        for (std::size_t j = 0; j < i; ++j)
            if (ground_mobs[j].type == profile.type || (profile.egg && ground_mobs[j].egg == profile.egg))
                throw "duplicate ground mob registration";
        by_kind[key] = static_cast<std::uint8_t>(i + 1);
    }
    return by_kind;
}();
} // namespace detail

[[nodiscard]] constexpr const GroundMobProfile* ground_mob_profile(EntityKind kind) noexcept {
    const auto id = static_cast<unsigned>(kind);
    const auto entry = id < entity_kind_count ? detail::ground_mob_index[id] : 0;
    return entry ? &ground_mobs[entry - 1] : nullptr;
}

// Descriptors describe size one. Multiply in single precision before
// using the dimensions in double-precision collision calculations.
// The `scale` attribute: 1 without a change (survival/creature_attributes).
[[nodiscard]] inline float creature_size(const Entity& body) {
    return body.saved_attributes().empty() ? 1.f : static_cast<float>(body.attribute(contracts::AttributeKey::scale, 1.));
}

[[nodiscard]] inline GroundMobProfile ground_body(const Entity& body) {
    auto profile = *ground_mob_profile(body.kind);
    if (equipped_kind(body.kind)) {
        const auto& e = body.mob().equipped().profile;
        if (wild_kind(body.kind)) {
            profile.health = e.maximum(ground_species(body.kind));
            if (body.kind == EntityKind::rabbit && contracts::wildlife::as<contracts::wildlife::Rabbit>(e).variant == 99)
                profile.attack = 8.f;
        }
        if (const auto* f = std::get_if<contracts::PhantomData>(&e.data)) {
            const float scale = (.9f + .2f * f->size) / .9f;
            profile.width *= scale;
            profile.height *= scale;
            profile.eyes *= scale;
            // Both releases keep the base value until size actually
            // changes. Positive sizes use a different attribute base.
            if (f->size) profile.attack = 6.f + f->size;
        }
        if (const auto* m = std::get_if<contracts::MountData>(&e.data)) {
            profile.health = static_cast<float>(m->maximum);
            profile.speed = static_cast<float>(m->speed);
            if (body.kind == EntityKind::camel && m->last_pose < 0) {
                profile.height -= 1.43f;
                profile.eyes = profile.height - .1f;
            }
        }
        if (const auto* s = std::get_if<contracts::StandData>(&e.data)) {
            if (s->marker) profile.width = profile.height = profile.eyes = 0.f;
            else if (s->small) {
                profile.height *= .5f;
                profile.width *= .5f;
                profile.eyes = profile.height;
            }
        }
        if (const auto* a = std::get_if<contracts::AllayData>(&e.data); a && a->cage_speed)
            profile.speed = .3f;
        if (body.kind == EntityKind::strider && body.mob().equipped().shivering)
            profile.speed = static_cast<float>(static_cast<double>(profile.speed) * (1. - .34f));
        if (e.young()) {
            const float scale = body.kind == EntityKind::parrot || body.kind == EntityKind::frog ||
                                body.kind == EntityKind::tadpole ? 1.f :
                                body.kind == EntityKind::armadillo ? .6f :
                                body.kind == EntityKind::turtle ? .3f :
                                body.kind == EntityKind::dolphin ? .65f :
                                body.kind == EntityKind::camel ? .45f :
                                body.kind == EntityKind::happy_ghast ? .2375f : .5f;
            profile.width *= scale;
            profile.height *= scale;
            profile.eyes = body.kind == EntityKind::piglin ? .97f :
                           body.kind == EntityKind::fox ? .2975f :
                           body.kind == EntityKind::mooshroom ? .665f : profile.eyes * scale;
            if (body.kind == EntityKind::hoglin || body.kind == EntityKind::zoglin) profile.attack = .5f;
        }
    }
    if (body.kind == EntityKind::warden && body.mob().warden.read().buried()) {
        profile.height = 1.f;
        profile.eyes = .85f;
    }
    if ((body.kind == EntityKind::cat && body.mob().cat().profile.age < 0) ||
        (body.kind == EntityKind::villager && body.resident().age < 0)) {
        profile.height *= .5f;
        profile.width *= .5f;
        profile.eyes *= .5f;
    }
    if (body.slime_family()) {
        const auto& slime = body.mob().slime;
        profile.width *= slime.size;
        profile.height *= slime.size;
        profile.eyes *= slime.size;
        profile.health = slime.maximum();
        profile.speed = .2f + .1f * slime.size;
        profile.attack = static_cast<float>(slime.size);
    }
    if (const auto size = creature_size(body); size != 1.f) {
        profile.width *= size;
        profile.height *= size;
        profile.eyes *= size;
    }
    return profile;
}

} // namespace circuit::gameplay

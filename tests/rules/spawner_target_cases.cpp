// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/spawner.hpp>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;
using circuit::test::require;

CIRCUIT_TEST("spawner mob routing binds each stable target to its own kind and canonical id") {
    PassiveSpawner cage{AnimalSpecies::cow, 180, 80, 86, 3, 5, 11, 3};
    const auto check = [&](SpawnerMob code, EntityKind kind, std::string_view name) {
        require(set_spawner_target(cage, name) && cage.extended() && cage.mob == code &&
                spawner_kind(cage) == kind && !animal_species(kind), "mob selection");
        require(set_spawner_target(cage, EntityKind::chicken) && !cage.extended() &&
                cage == PassiveSpawner{AnimalSpecies::chicken, 180, 80, 86, 3, 5, 11, 3} &&
                spawner_kind(cage) == EntityKind::chicken, "switching back retains the entire profile");
    };
    check(SpawnerMob::endermite, EntityKind::endermite, "minecraft:endermite");
    check(SpawnerMob::creeper, EntityKind::creeper, "minecraft:creeper");
    check(SpawnerMob::zombie, EntityKind::zombie, "minecraft:zombie");
    check(SpawnerMob::drowned, EntityKind::drowned, "minecraft:drowned");
    check(SpawnerMob::zombified_piglin, EntityKind::zombified_piglin, "minecraft:zombified_piglin");
    check(SpawnerMob::skeleton, EntityKind::skeleton, "minecraft:skeleton");
    check(SpawnerMob::stray, EntityKind::stray, "minecraft:stray");
    check(SpawnerMob::bogged, EntityKind::bogged, "minecraft:bogged");
    check(SpawnerMob::cod, EntityKind::cod, "minecraft:cod");
    check(SpawnerMob::salmon, EntityKind::salmon, "minecraft:salmon");
    check(SpawnerMob::tropical_fish, EntityKind::tropical_fish, "minecraft:tropical_fish");
    check(SpawnerMob::pufferfish, EntityKind::pufferfish, "minecraft:pufferfish");
    check(SpawnerMob::spider, EntityKind::spider, "minecraft:spider");
    check(SpawnerMob::cave_spider, EntityKind::cave_spider, "minecraft:cave_spider");
    check(SpawnerMob::silverfish, EntityKind::silverfish, "minecraft:silverfish");
    check(SpawnerMob::iron_golem, EntityKind::iron_golem, "minecraft:iron_golem");
    check(SpawnerMob::slime, EntityKind::slime, "minecraft:slime");
    check(SpawnerMob::magma_cube, EntityKind::magma_cube, "minecraft:magma_cube");
    check(SpawnerMob::husk, EntityKind::husk, "minecraft:husk");
    check(SpawnerMob::wither_skeleton, EntityKind::wither_skeleton, "minecraft:wither_skeleton");
    check(SpawnerMob::enderman, EntityKind::enderman, "minecraft:enderman");
    check(SpawnerMob::blaze, EntityKind::blaze, "minecraft:blaze");
    check(SpawnerMob::ghast, EntityKind::ghast, "minecraft:ghast");
    check(SpawnerMob::witch, EntityKind::witch, "minecraft:witch");
    check(SpawnerMob::cat, EntityKind::cat, "minecraft:cat");
    check(SpawnerMob::villager, EntityKind::villager, "minecraft:villager");
    check(SpawnerMob::zombie_villager, EntityKind::zombie_villager, "minecraft:zombie_villager");
    check(SpawnerMob::breeze, EntityKind::breeze, "minecraft:breeze");
    check(SpawnerMob::horse, EntityKind::horse, "minecraft:horse");
    check(SpawnerMob::armor_stand, EntityKind::armor_stand, "minecraft:armor_stand");
    check(SpawnerMob::camel, EntityKind::camel, "minecraft:camel");
    check(SpawnerMob::allay, EntityKind::allay, "minecraft:allay");
    check(SpawnerMob::hoglin, EntityKind::hoglin, "minecraft:hoglin");
    check(SpawnerMob::piglin, EntityKind::piglin, "minecraft:piglin");
    check(SpawnerMob::piglin_brute, EntityKind::piglin_brute, "minecraft:piglin_brute");
    check(SpawnerMob::strider, EntityKind::strider, "minecraft:strider");
    check(SpawnerMob::donkey, EntityKind::donkey, "minecraft:donkey");
    check(SpawnerMob::mule, EntityKind::mule, "minecraft:mule");
    check(SpawnerMob::skeleton_horse, EntityKind::skeleton_horse, "minecraft:skeleton_horse");
    check(SpawnerMob::zombie_horse, EntityKind::zombie_horse, "minecraft:zombie_horse");
    check(SpawnerMob::llama, EntityKind::llama, "minecraft:llama");
    check(SpawnerMob::trader_llama, EntityKind::trader_llama, "minecraft:trader_llama");
    check(SpawnerMob::happy_ghast, EntityKind::happy_ghast, "minecraft:happy_ghast");
    check(SpawnerMob::giant, EntityKind::giant, "minecraft:giant");
    check(SpawnerMob::creaking, EntityKind::creaking, "minecraft:creaking");
    check(SpawnerMob::bat, EntityKind::bat, "minecraft:bat");
    check(SpawnerMob::parrot, EntityKind::parrot, "minecraft:parrot");
    check(SpawnerMob::wolf, EntityKind::wolf, "minecraft:wolf");
    check(SpawnerMob::ocelot, EntityKind::ocelot, "minecraft:ocelot");
    check(SpawnerMob::turtle, EntityKind::turtle, "minecraft:turtle");
    check(SpawnerMob::squid, EntityKind::squid, "minecraft:squid");
    check(SpawnerMob::glow_squid, EntityKind::glow_squid, "minecraft:glow_squid");
    check(SpawnerMob::dolphin, EntityKind::dolphin, "minecraft:dolphin");
    check(SpawnerMob::axolotl, EntityKind::axolotl, "minecraft:axolotl");
    check(SpawnerMob::frog, EntityKind::frog, "minecraft:frog");
    check(SpawnerMob::tadpole, EntityKind::tadpole, "minecraft:tadpole");
    check(SpawnerMob::bee, EntityKind::bee, "minecraft:bee");
    check(SpawnerMob::armadillo, EntityKind::armadillo, "minecraft:armadillo");
    check(SpawnerMob::goat, EntityKind::goat, "minecraft:goat");
    check(SpawnerMob::panda, EntityKind::panda, "minecraft:panda");
    check(SpawnerMob::fox, EntityKind::fox, "minecraft:fox");
    check(SpawnerMob::rabbit, EntityKind::rabbit, "minecraft:rabbit");
    check(SpawnerMob::polar_bear, EntityKind::polar_bear, "minecraft:polar_bear");
    check(SpawnerMob::mooshroom, EntityKind::mooshroom, "minecraft:mooshroom");
    check(SpawnerMob::sniffer, EntityKind::sniffer, "minecraft:sniffer");
    check(SpawnerMob::wandering_trader, EntityKind::wandering_trader, "minecraft:wandering_trader");
    check(SpawnerMob::wither, EntityKind::wither, "minecraft:wither");
    check(SpawnerMob::snow_golem, EntityKind::snow_golem, "minecraft:snow_golem");
    check(SpawnerMob::shulker, EntityKind::shulker, "minecraft:shulker");
    check(SpawnerMob::guardian, EntityKind::guardian, "minecraft:guardian");
    check(SpawnerMob::elder_guardian, EntityKind::elder_guardian, "minecraft:elder_guardian");
    check(SpawnerMob::phantom, EntityKind::phantom, "minecraft:phantom");
    check(SpawnerMob::pillager, EntityKind::pillager, "minecraft:pillager");
    check(SpawnerMob::vindicator, EntityKind::vindicator, "minecraft:vindicator");
    check(SpawnerMob::evoker, EntityKind::evoker, "minecraft:evoker");
    check(SpawnerMob::ravager, EntityKind::ravager, "minecraft:ravager");
    check(SpawnerMob::vex, EntityKind::vex, "minecraft:vex");
    check(SpawnerMob::illusioner, EntityKind::illusioner, "minecraft:illusioner");
    check(SpawnerMob::zoglin, EntityKind::zoglin, "minecraft:zoglin");
    for (auto kind : {EntityKind::cow, EntityKind::sheep, EntityKind::pig, EntityKind::chicken})
        require(set_spawner_target(cage, kind) && spawner_kind(cage) == kind && cage.species == animal_species(kind),
                "old canonical species");
    const auto original = cage;
    require(!set_spawner_target(cage, "minecraft:unknown") && !set_spawner_target(cage, EntityKind::boat) &&
            !set_spawner_target(cage, "zombie") && cage == original, "only canonical targets");
    cage.mob = SpawnerMob::zombie;
    require(!spawner_kind(cage), "ambiguous targets are invalid");
}
} // namespace

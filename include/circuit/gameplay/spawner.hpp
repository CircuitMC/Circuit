// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <array>

namespace circuit::gameplay {

// The first four entries preserve marker 87. The rest use the order
// of contracts::SpawnerMob, independent of entity and registry ids.
inline constexpr std::array spawner_kinds{
    EntityKind::chicken, EntityKind::cow, EntityKind::sheep, EntityKind::pig,
    EntityKind::endermite, EntityKind::creeper, EntityKind::zombie, EntityKind::drowned,
    EntityKind::zombified_piglin, EntityKind::skeleton, EntityKind::stray, EntityKind::bogged,
    EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish,
    EntityKind::spider, EntityKind::cave_spider, EntityKind::silverfish, EntityKind::iron_golem,
    EntityKind::slime, EntityKind::magma_cube,
    EntityKind::husk, EntityKind::wither_skeleton, EntityKind::enderman,
    EntityKind::blaze, EntityKind::ghast, EntityKind::witch, EntityKind::cat,
    EntityKind::villager, EntityKind::zombie_villager, EntityKind::breeze,
    EntityKind::horse, EntityKind::armor_stand, EntityKind::camel, EntityKind::allay,
    EntityKind::hoglin, EntityKind::piglin, EntityKind::piglin_brute, EntityKind::zoglin, EntityKind::strider,
    EntityKind::donkey, EntityKind::mule, EntityKind::skeleton_horse, EntityKind::zombie_horse, EntityKind::llama, EntityKind::trader_llama,
    EntityKind::happy_ghast,
    EntityKind::pillager, EntityKind::vindicator, EntityKind::evoker,
    EntityKind::ravager, EntityKind::vex, EntityKind::illusioner,
    EntityKind::wither, EntityKind::snow_golem, EntityKind::shulker,
    EntityKind::guardian, EntityKind::elder_guardian, EntityKind::phantom,
    EntityKind::bat, EntityKind::parrot, EntityKind::wolf,
    EntityKind::ocelot, EntityKind::turtle, EntityKind::squid,
    EntityKind::glow_squid, EntityKind::dolphin, EntityKind::axolotl,
    EntityKind::frog, EntityKind::tadpole, EntityKind::bee,
    EntityKind::armadillo, EntityKind::goat, EntityKind::panda,
    EntityKind::fox, EntityKind::rabbit, EntityKind::polar_bear,
    EntityKind::mooshroom, EntityKind::sniffer, EntityKind::wandering_trader,
    EntityKind::giant, EntityKind::creaking
};
static_assert(spawner_kinds.size() == static_cast<unsigned>(contracts::SpawnerMob::creaking));
static_assert(spawner_kinds.back() == EntityKind::creaking);

[[nodiscard]] constexpr std::optional<EntityKind> spawner_kind(const contracts::PassiveSpawner& cage) noexcept {
    if (!cage.valid()) return {};
    return spawner_kinds[cage.code() - 1];
}

// Change only the target. A rejected id leaves both the choice and
// the seven clock and range fields unmodified.
[[nodiscard]] constexpr bool set_spawner_target(contracts::PassiveSpawner& cage, EntityKind kind) noexcept {
    for (std::size_t i = 0; i < spawner_kinds.size(); ++i) {
        if (kind != spawner_kinds[i]) continue;
        if (const auto passive = animal_species(kind)) {
            cage.species = *passive;
            cage.mob = {};
        } else {
            cage.species = {};
            cage.mob = static_cast<contracts::SpawnerMob>(i + 1);
        }
        return true;
    }
    return false;
}

[[nodiscard]] inline bool set_spawner_target(contracts::PassiveSpawner& cage, std::string_view id) noexcept {
    for (auto kind : spawner_kinds)
        if (entity_kind_name(kind) == id) return set_spawner_target(cage, kind);
    return false;
}

[[nodiscard]] constexpr std::optional<EntityKind> spawner_kind(std::string_view id) noexcept {
    for (auto kind : spawner_kinds) if (entity_kind_name(kind) == id) return kind;
    return {};
}

// Whether a spawner can create this candidate with all of its data.
[[nodiscard]] bool spawner_supports(const contracts::trial::Spawn&) noexcept;

} // namespace circuit::gameplay

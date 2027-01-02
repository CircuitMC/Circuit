// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/runtime/strict.hpp>
#include <array>
#include <memory>
#include <string_view>
#include <vector>

// Births and animals under the rule sets before v15. The header uses only what
// 681aa646 has as well, so that the same scene could run there for the digests.
namespace circuit::test::older {
namespace rt = circuit::runtime;

inline constexpr std::array kinds{EntityKind::zombie, EntityKind::husk, EntityKind::drowned, EntityKind::zombified_piglin,
    EntityKind::zombie_villager, EntityKind::skeleton, EntityKind::stray, EntityKind::bogged, EntityKind::wither_skeleton,
    EntityKind::spider, EntityKind::cave_spider, EntityKind::piglin, EntityKind::pillager, EntityKind::vindicator,
    EntityKind::illusioner, EntityKind::vex,
    // These open and close doors.
    EntityKind::villager, EntityKind::piglin_brute};

inline CommandBody born(EntityKind kind, Vec3 at) {
    using enum EntityKind;
    if (kind == spider || kind == cave_spider)
        return SpawnSpider{.position = at, .health = kind == spider ? 16.f : 12.f, .cave = kind == cave_spider, .natural = true};
    if (kind == skeleton || kind == stray || kind == bogged || kind == wither_skeleton) {
        const auto species = skeleton_species(kind);
        return SpawnSkeleton{.species = species, .position = at, .health = skeleton_max_health(species), .natural = true};
    }
    if (kind == zombie_villager || kind == villager)
        return SpawnResident{.position = at, .natural = true, .infected = kind == zombie_villager};
    if (kind == piglin || kind == piglin_brute || kind == pillager || kind == vindicator || kind == illusioner || kind == vex) {
        const auto species = ground_species(kind);
        return SpawnGroundMob{.species = species, .position = at, .health = ground_max_health(species), .natural = true,
                              .equipment = EquipmentProfile::initial(species)};
    }
    return SpawnZombie{.position = at, .natural = true, .drowned = kind == drowned, .zombified_piglin = kind == zombified_piglin,
                       .husk = kind == husk};
}

// A table of one enchantment: what a birth with enchantments would draw shows.
inline rt::EngineOptions options() {
    rt::EngineOptions out;
    out.overworld_floor_y = 63;
    auto data = std::make_shared<GameData>();
    data->table_enchantments = {{.id = 3, .weight = 10, .max_level = 3, .min_cost = {1, 1}, .max_cost = {60, 1}}};
    data->with_enchantments = [](const ComponentPatch& base, bool, const auto&, bool, std::int32_t) { return std::optional(base); };
    out.data = std::move(data);
    return out;
}

inline WorldDump empty_world() {
    WorldDump seed;
    seed.entity_namespace = circuit::entity::Uuid{161, 83};
    seed.next_entity_id = 1;
    return seed;
}

// What the older rules have: animals that fall, rest, grow up and breed.
inline std::unique_ptr<rt::Engine> animals(const rt::EngineFactory& make, const VersionBundle& bundle) {
    const auto seed = empty_world();
    auto engine = make(bundle, 41, options(), &seed);
    Admissions admit;
    engine->advance(admit({ticket(11, {3, 0}, 3), SetDifficulty{3}, SetDayTime{64 * 24000 + 18000}}));
    std::vector<CommandBody> all;
    int row = 0;
    for (const auto species : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::chicken}) {
        const auto egg = species == AnimalSpecies::chicken ? std::optional<std::int32_t>{150} : std::nullopt;
        const double z = .5 + 6 * row++;
        for (const double side : {0., 1.5}) all.push_back(SpawnAnimal{species, {40.5 + side, 64., z}, 0, 600, egg});
        for (const double height : {70., 74.}) all.push_back(SpawnAnimal{species, {height - 20., height, z}, 0, 0, egg});
        all.push_back(SpawnAnimal{species, {60.5, 64., z}, -100, 0, egg});
    }
    engine->advance(admit(std::move(all)));
    for (int i = 0; i < 200; ++i) engine->advance({});
    return engine;
}
} // namespace circuit::test::older

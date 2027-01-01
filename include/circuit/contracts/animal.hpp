// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstdint>
#include <optional>

namespace circuit::contracts {

// Tag 59 creates a stationary, persistent animal with NoAI and
// NoGravity. Keep this separate from the legacy free-form summon intent.
enum class AnimalSpecies : std::uint8_t { chicken = 1, cow = 2, sheep = 3, pig = 4 };
// Stable state values, independent of client registry order.
enum class AnimalVariant : std::uint8_t { temperate, warm, cold };

// Additional pig NBT has its own replay tag. Old summons do not
// acquire a saddle or an implicit gravity override on decode.
struct PigOptions {
    bool saddled{}, silent{}, fixed_gravity{};
    float drop{};
    ComponentPatch components{};
    bool operator==(const PigOptions&) const = default;
};

struct SpawnAnimal {
    AnimalSpecies species{};
    Vec3 position;
    std::int32_t age{}, in_love{};
    // An explicit signed countdown is required for chickens only.
    std::optional<std::int32_t> egg_lay_time{};
    // Tag 69 opts into an AI cow with NoGravity and a zero speed
    // override. It must never be inferred from a legacy animal body.
    bool controlled_cow{};
    // Tag 73 selects a normal-gravity adult. Never infer it from tag 69.
    bool mobile_cow{};
    // Controlled white sheep (74) and chickens (75) use distinct tags.
    // Both are zero-speed, persistent adults with gravity disabled.
    // Pigs use tag 78 with an explicit mode for these two flags.
    bool controlled_livestock{};
    // Tags 76 and 77 create adult sheep and chickens with their normal
    // movement attribute. A zero-speed override is a different input.
    bool mobile_livestock{};
    // Tag 90 carries a nonwhite sheep and its explicit movement profile.
    // Zero retains the original tags and payloads.
    std::uint8_t wool_color{};
    // Tag 96 carries a nondefault variant and its movement profile.
    AnimalVariant variant{};
    // Tag 98 carries only species and position. World rules determine
    // the mobile profile, variant, and initial chicken egg timer.
    bool natural{};
    std::optional<PigOptions> pig{};
    bool operator==(const SpawnAnimal&) const = default;
};

[[nodiscard]] constexpr bool valid_animal(AnimalSpecies species, bool has_egg_timer) noexcept {
    switch (species) {
    case AnimalSpecies::chicken: return has_egg_timer;
    case AnimalSpecies::cow:
    case AnimalSpecies::pig:
    case AnimalSpecies::sheep: return !has_egg_timer;
    }
    return false;
}

// Stable cage codes. Values 1 through 4 already belong to AnimalSpecies.
// The cage chooses exactly one target. These codes never identify a live
// animal, a network entity type or a general-purpose summon command.
enum class SpawnerMob : std::uint8_t {
    none = 0, endermite = 5, creeper, zombie, drowned, zombified_piglin,
    skeleton, stray, bogged, cod, salmon, tropical_fish, pufferfish, spider, cave_spider, silverfish, iron_golem, slime, magma_cube, husk, wither_skeleton, enderman,
    blaze, ghast, witch, cat, villager, zombie_villager, breeze,
    horse, armor_stand, camel, allay, hoglin, piglin, piglin_brute, zoglin, strider,
    donkey, mule, skeleton_horse, zombie_horse, llama, trader_llama, happy_ghast,
    pillager, vindicator, evoker, ravager, vex, illusioner,
    wither, snow_golem, shulker, guardian, elder_guardian, phantom,
    bat, parrot, wolf, ocelot, turtle, squid,
    glow_squid, dolphin, axolotl, frog, tadpole, bee,
    armadillo, goat, panda, fox, rabbit, polar_bear,
    mooshroom, sniffer, wandering_trader, giant, creaking
};

// A single target with no weighted alternatives or custom entity data.
// Keep the original passive initializer and its seven bounds. The second
// discriminator uses the padding before the first timer.
struct PassiveSpawner {
    AnimalSpecies species{};
    SpawnerMob mob{};
    std::int16_t delay{20}, min_delay{200}, max_delay{800}, count{4}, nearby{6}, activation_range{16}, spawn_range{4};

    constexpr PassiveSpawner() = default;
    explicit constexpr PassiveSpawner(AnimalSpecies target) : species(target) {}
    explicit constexpr PassiveSpawner(SpawnerMob target) : mob(target) {}
    constexpr PassiveSpawner(AnimalSpecies target, std::int16_t wait, std::int16_t low, std::int16_t high,
                             std::int16_t attempts, std::int16_t limit, std::int16_t reach, std::int16_t radius)
        : species(target), delay(wait), min_delay(low), max_delay(high), count(attempts), nearby(limit),
          activation_range(reach), spawn_range(radius) {}

    [[nodiscard]] constexpr bool extended() const noexcept { return mob != SpawnerMob::none; }
    [[nodiscard]] constexpr bool fits(std::int32_t protocol) const noexcept {
        return mob != SpawnerMob::happy_ghast || protocol == 772;
    }
    [[nodiscard]] constexpr bool spider() const noexcept {
        return mob == SpawnerMob::spider || mob == SpawnerMob::cave_spider;
    }
    [[nodiscard]] constexpr bool slime() const noexcept {
        return mob == SpawnerMob::slime || mob == SpawnerMob::magma_cube;
    }
    [[nodiscard]] constexpr bool undead_variant() const noexcept {
        return mob == SpawnerMob::husk || mob == SpawnerMob::wither_skeleton;
    }
    [[nodiscard]] constexpr std::uint8_t code() const noexcept {
        return extended() ? static_cast<std::uint8_t>(mob) : static_cast<std::uint8_t>(species);
    }
    [[nodiscard]] constexpr bool valid() const noexcept {
        const bool target = extended() ? species == AnimalSpecies{} &&
                    (mob >= SpawnerMob::endermite && mob <= SpawnerMob::creaking)
                                       : valid_animal(species, species == AnimalSpecies::chicken);
        return target &&
               delay >= -1 && min_delay >= 1 && min_delay <= max_delay &&
               count >= 1 && count <= 16 && nearby >= 1 && nearby <= 64 &&
               activation_range >= 1 && activation_range <= 32 && spawn_range >= 1 && spawn_range <= 8;
    }
    bool operator==(const PassiveSpawner&) const = default;
};
static_assert(sizeof(PassiveSpawner) == 16);

} // namespace circuit::contracts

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

// One unmodified adult, without weighted alternatives. The finite
// limits bound both placement work and the region inspected per tick.
struct PassiveSpawner {
    AnimalSpecies species{};
    std::int16_t delay{20}, min_delay{200}, max_delay{800}, count{4}, nearby{6}, activation_range{16}, spawn_range{4};

    [[nodiscard]] constexpr bool valid() const noexcept {
        return valid_animal(species, species == AnimalSpecies::chicken) &&
               delay >= -1 && min_delay >= 1 && min_delay <= max_delay &&
               count >= 1 && count <= 16 && nearby >= 1 && nearby <= 64 &&
               activation_range >= 1 && activation_range <= 32 && spawn_range >= 1 && spawn_range <= 8;
    }
    bool operator==(const PassiveSpawner&) const = default;
};

} // namespace circuit::contracts

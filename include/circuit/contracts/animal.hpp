// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstdint>
#include <optional>

namespace circuit::contracts {

// Tag 59 creates a stationary, persistent animal with NoAI and
// NoGravity. Keep this separate from the legacy free-form summon intent.
enum class AnimalSpecies : std::uint8_t { chicken = 1, cow = 2, sheep = 3 };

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
    bool controlled_livestock{};
    // Tags 76 and 77 create adult sheep and chickens with their normal
    // movement attribute. A zero-speed override is a different input.
    bool mobile_livestock{};
    bool operator==(const SpawnAnimal&) const = default;
};

[[nodiscard]] constexpr bool valid_animal(AnimalSpecies species, bool has_egg_timer) noexcept {
    switch (species) {
    case AnimalSpecies::chicken: return has_egg_timer;
    case AnimalSpecies::cow:
    case AnimalSpecies::sheep: return !has_egg_timer;
    }
    return false;
}

} // namespace circuit::contracts

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstdint>
#include <optional>

namespace circuit::contracts {

// Explicit input for a stationary, persistent animal with NoAI and
// NoGravity. Keep this separate from the legacy free-form summon intent.
enum class AnimalSpecies : std::uint8_t { chicken = 1, cow = 2, sheep = 3 };

struct SpawnAnimal {
    AnimalSpecies species{};
    Vec3 position;
    std::int32_t age{}, in_love{};
    // An explicit signed countdown is required for chickens only.
    std::optional<std::int32_t> egg_lay_time{};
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

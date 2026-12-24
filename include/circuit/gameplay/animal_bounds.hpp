// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

// The floor also selects the marker for a falling walking cow.
inline constexpr std::int32_t legacy_walking_min_y = -64;

[[nodiscard]] constexpr std::int32_t walking_floor(contracts::DimensionId level) noexcept {
    return level == contracts::DimensionId::overworld ? legacy_walking_min_y : 0;
}

// Offspring can grow and breed in their own dimension. The two special
// adult profiles belong only to eggs placed in the Nether or the End.
// A summon, natural group or cage cannot migrate by changing its column.
[[nodiscard]] constexpr bool breeding_host(EntityKind kind, animal::BreedOrigin origin,
                                            contracts::DimensionId level) noexcept {
    using enum animal::BreedOrigin;
    if (level == contracts::DimensionId::overworld) return origin != egg_cow && origin != egg_flock;
    if (!contracts::valid_dimension(static_cast<std::uint8_t>(level)) || !animal_species(kind)) return false;
    if (origin == born) return true;
    if (kind == EntityKind::cow) return origin == walking_born || origin == egg_cow;
    return origin == flock_born || origin == egg_flock;
}

// A walking adult that an egg, a cage or a trial creates, or that shearing
// leaves behind. Outside the Overworld every source shares the two local
// profiles, whatever its origin at home.
[[nodiscard]] constexpr animal::BreedOrigin local_origin(EntityKind kind, contracts::DimensionId level,
                                                         animal::BreedOrigin home) noexcept {
    if (level == contracts::DimensionId::overworld) return home;
    return kind == EntityKind::cow ? animal::BreedOrigin::egg_cow : animal::BreedOrigin::egg_flock;
}

// A mobile animal can be thrown above the ceiling, like any other creature.
// One subject to gravity can fall below the terrain without leaving the horizontal
// column. The v15 rule and origin are verified at admission.
// Keep the regular restore safety bound and the old stationary interval.
[[nodiscard]] inline bool valid_animal_height(const Entity& e, contracts::WorldShape shape) noexcept {
    if (shape.contains_position_y(e.position.y)) return true;
    const auto ceiling = static_cast<double>(shape.min_y) + shape.height;
    if (e.position.y >= ceiling)
        return e.position.y < ceiling + 4096.0 && e.has_breeding_activity() &&
               (e.animal().activity.origin == animal::BreedOrigin::born || e.animal().activity.walking());
    return e.position.y < shape.min_y && e.position.y >= shape.min_y - 131072.0 &&
           e.has_breeding_activity() &&
           (e.animal().activity.origin == animal::BreedOrigin::born || e.animal().activity.walking()) &&
           !e.animal().no_gravity && !e.on_ground;
}

// The heights a restored world accepts for an actor. Nothing in the rules
// keeps one between the build limits.
[[nodiscard]] constexpr bool restorable_height(double y, contracts::WorldShape shape) noexcept {
    return y >= shape.min_y - 131072.0 && y < static_cast<double>(shape.min_y) + shape.height + 4096.0;
}
[[nodiscard]] inline bool valid_creature_height(const Entity& e, contracts::WorldShape shape) noexcept {
    return animal_species(e.kind) ? valid_animal_height(e, shape) : restorable_height(e.position.y, shape);
}

} // namespace circuit::gameplay

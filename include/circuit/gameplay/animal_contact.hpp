// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <string_view>

namespace circuit::gameplay {

[[nodiscard]] constexpr std::optional<EntityKind> fish_bucket_kind(std::uint16_t item) noexcept {
    switch (item) {
    case items::axolotl_bucket: return EntityKind::axolotl;
    case items::tadpole_bucket: return EntityKind::tadpole;
    case items::cod_bucket: return EntityKind::cod;
    case items::salmon_bucket: return EntityKind::salmon;
    case items::tropical_fish_bucket: return EntityKind::tropical_fish;
    case items::pufferfish_bucket: return EntityKind::pufferfish;
    default: return {};
    }
}

[[nodiscard]] constexpr std::optional<EntityKind> spawn_egg_kind(std::uint16_t item) noexcept {
    switch (item) {
    case items::chicken_spawn_egg: return EntityKind::chicken;
    case items::cow_spawn_egg: return EntityKind::cow;
    case items::pig_spawn_egg: return EntityKind::pig;
    case items::sheep_spawn_egg: return EntityKind::sheep;
    case items::endermite_spawn_egg: return EntityKind::endermite;
    case items::zombie_spawn_egg: return EntityKind::zombie;
    case items::zombie_villager_spawn_egg: return EntityKind::zombie_villager;
    case items::husk_spawn_egg: return EntityKind::husk;
    case items::drowned_spawn_egg: return EntityKind::drowned;
    case items::zombified_piglin_spawn_egg: return EntityKind::zombified_piglin;
    case items::skeleton_spawn_egg: return EntityKind::skeleton;
    case items::wither_skeleton_spawn_egg: return EntityKind::wither_skeleton;
    case items::stray_spawn_egg: return EntityKind::stray;
    case items::bogged_spawn_egg: return EntityKind::bogged;
    case items::cod_spawn_egg: return EntityKind::cod;
    case items::salmon_spawn_egg: return EntityKind::salmon;
    case items::tropical_fish_spawn_egg: return EntityKind::tropical_fish;
    case items::pufferfish_spawn_egg: return EntityKind::pufferfish;
    default:
        for (const auto& mob : ground_mobs) if (item && mob.egg == item) return mob.kind;
        return {};
    }
}

// Both the session and the simulation check the current record. A later
// player action must still verify hand, pose, reach and the target ID.
[[nodiscard]] inline bool can_contact_animal(const Entity& e, std::string_view rules,
                                             contracts::DimensionId level) noexcept {
    if (e.kind == EntityKind::pig &&
        (rules != contracts::portal_rules || (level != contracts::DimensionId::overworld && !e.has_breeding_activity())))
        return false;
    if (e.returns || !e.matches_kind() || !animal_species(e.kind)) return false;
    const auto& p = e.animal();
    if (p.injury.dead(e.kind)) return false;
    if (!e.has_breeding_activity()) return p.timers.no_ai && (p.no_gravity ||
        (rules == contracts::portal_rules && e.animal_traits().held_motion));
    if (rules != contracts::portal_rules || !breeding_host(e.kind, p.activity.origin, level) || p.timers.no_ai)
        return false;
    if (p.no_gravity && !e.animal_traits().floating)
        return p.activity.origin == animal::BreedOrigin::controlled;
    return p.activity.origin == animal::BreedOrigin::born || p.activity.walking();
}

namespace animal {
// Keep a hostile target out of the feeding, shearing and breeding paths.
[[nodiscard]] inline bool melee_candidate(const Entity& e, const contracts::VersionBundle& bundle,
                                           contracts::DimensionId level) {
    if (e.has_ground_body())
        return !e.returns && e.has_active_kind(bundle.rules->id) && e.hostile_mob().health > 0;
    if (e.fish_family())
        return !e.returns && e.has_active_kind(bundle.rules->id) && e.supports_fish(bundle) && e.fish().health > 0;
    if (e.skeleton_family())
        return !e.returns && e.has_active_kind(bundle.rules->id) && e.supports_skeleton(bundle) && e.skeleton().health > 0;
    if (e.zombie_family())
        return !e.returns && e.has_active_kind(bundle.rules->id) && e.supports_zombie(bundle) && e.zombie().health > 0;
    if (e.kind == EntityKind::endermite)
        return !e.returns && e.has_active_kind(bundle.rules->id) && e.supports_endermite(bundle) && e.endermite().health > 0;
    return can_contact_animal(e, bundle.rules->id, level);
}
} // namespace animal

} // namespace circuit::gameplay

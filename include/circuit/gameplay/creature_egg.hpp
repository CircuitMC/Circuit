// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/spawn_eggs.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

[[nodiscard]] constexpr bool zombie_egg(EntityKind kind) noexcept {
    return kind == EntityKind::zombie || kind == EntityKind::zombie_villager || kind == EntityKind::husk ||
           kind == EntityKind::drowned || kind == EntityKind::zombified_piglin;
}

[[nodiscard]] constexpr bool creature_egg(EntityKind kind) noexcept {
    return zombie_egg(kind) || skeleton_species(kind) != contracts::SkeletonSpecies::none ||
           (kind != EntityKind::armor_stand && ground_mob_profile(kind)) ||
           fish_species(kind) != contracts::FishSpecies::none;
}

// Check a decoded item before any observable preparation, including
// random draws. The callback may also be supplied by an embedder.
[[nodiscard]] inline bool valid_creature_egg(const EggData& data, int protocol) noexcept {
    const auto kind = data.kind;
    if (kind == EntityKind::happy_ghast && protocol != 772) return false;
    if (!creature_egg(kind) || (protocol != 769 && protocol != 772) ||
        data.age || data.variant || data.color || data.egg_lay_time || data.lifetime) return false;
    const auto& c = data.creature;
    if (c.can_join_raid && kind != EntityKind::witch) return false;
    if (kind == EntityKind::cat) {
        if (!c.cat.valid() || (!c.cat_variant && c.cat.variant != contracts::CatVariant::black)) return false;
    } else if (c.cat_variant || c.cat != contracts::CatProfile{}) return false;
    const bool fish = fish_species(kind) != contracts::FishSpecies::none;
    const bool archer = skeleton_species(kind) != contracts::SkeletonSpecies::none;
    const bool slime = kind == EntityKind::slime || kind == EntityKind::magma_cube;
    if (!slime && (c.slime_size || c.was_on_ground)) return false;
    if (c.slime_size && (!*c.slime_size || *c.slime_size > 127)) return false;
    const auto* mob = ground_mob_profile(kind);
    const auto limit = fish ? 3.f : slime ? 1024.f : mob ? mob->health :
                       contracts::skeleton_max_health(skeleton_species(kind));
    if (c.health && !(*c.health > 0.f && *c.health <= limit)) return false;
    if ((c.baby || c.break_doors) && !zombie_egg(kind)) return false;
    if (c.pick_up && !zombie_egg(kind) && !archer) return false;
    if (c.player_created && kind != EntityKind::iron_golem) return false;
    if (c.power && (kind != EntityKind::ghast || *c.power > contracts::max_creeper_radius)) return false;
    if (c.sheared && kind != EntityKind::bogged) return false;
    if (c.ignited || c.powered || c.fuse || c.radius) {
        if (kind != EntityKind::creeper || c.radius.value_or(0) > contracts::max_creeper_radius) return false;
    }
    if ((c.from_bucket && !fish) || (c.puff && (kind != EntityKind::pufferfish || c.puff > 2))) return false;
    if (!c.pattern) return true;
    if (kind == EntityKind::salmon) return *c.pattern >= 0 && *c.pattern <= 2;
    return kind == EntityKind::tropical_fish &&
           (protocol == 769 || *c.pattern == contracts::normalized_tropical_variant(*c.pattern));
}

} // namespace circuit::gameplay

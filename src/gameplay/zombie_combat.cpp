// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_attacker.hpp"
#include "zombie_combat.hpp"
#include "animal_resistance.hpp"
#include "hostile.hpp"
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail {

ZombieCombat zombie_combat(const Entity& e) {
    ZombieCombat values;
    if (e.kind == EntityKind::zombified_piglin) values.damage = 5.f;
    if (e.skeleton_family()) {
        // Spawn preparation installs the follow-range modifier and the
        // four-point attack base together. An explicit compound has the
        // two-point base even if it supplies a stone sword.
        values.damage = e.kind == EntityKind::wither_skeleton &&
                        e.undead().loadout.get().follow_bonus ? 4.f : 2.f;
        values.armor = 0.f;
    }
    const auto& gear = e.undead().loadout;
    if (!gear.present()) return values;
    const auto& p = gear.get();
    values.knockback_resistance = p.knockback_bonus.value_or(0.);
    if (!e.tick_count) return values;
    if (const auto tool = equipment::weapon(p.equipment[0].item)) values.damage += tool->damage;
    for (std::size_t i = 2; i < p.equipment.size(); ++i) {
        const auto* piece = equipment::wearable(p.equipment[i].item);
        if (!piece || piece->slot != static_cast<equipment::Slot>(i)) continue;
        values.armor += piece->armor;
        values.toughness += piece->toughness;
        values.knockback_resistance += piece->knockback_resistance;
    }
    values.knockback_resistance = std::min(1., values.knockback_resistance);
    return values;
}

bool wound_zombie(Entity& e, float amount, bool armored, bool from_player, bool bypass, bool kill,
                  CreatureDefense defense) {
    if (defense.immune) return false;
    armored = defense.armor.value_or(armored);
    auto& z = e.undead();
    if (!z.health || (z.invulnerable && !bypass) || !(amount >= 0) || !std::isfinite(amount)) return false;
    const auto prior = z.protected_hit() ? z.activity.last_hit : 0.f;
    if (z.protected_hit() && amount <= prior) return false;
    auto points = amount - prior;
    if (armored && points > 0) {
        const auto gear = zombie_combat(e);
        points = damage::after_armor(points, gear.armor, gear.toughness, defense.armor_adjustment);
    }
    points = kill ? z.health : defense.reduce(e, points);
    z.health = std::max(0.f, z.health - points);
    if (!z.protected_hit()) {
        z.restored_hurt = 0;
        z.hurt_time = 10;
    }
    if (from_player) z.player_credit = player_credit_ticks;
    if (!z.health) {
        z.activity = {.arrow_fire = z.activity.arrow_fire};
        if (e.skeleton_family()) {
            auto& arm = e.skeleton();
            arm.draw = arm.shot_delay = arm.sight_ticks = 0;
        } else {
            auto& arm = e.zombie();
            arm.throw_delay = arm.sight_ticks = 0;
        }
        z.aggressive = false;
        if (e.kind == EntityKind::zombified_piglin) e.piglin() = {};
        z.player_credit = 0;
    }
    if (z.spawn_guard && !z.health) {
        z.spawn_guard = 0;
        return true;
    }
    const auto limit = contracts::skeleton_max_health(skeleton_species(e.kind));
    note_hostile_hit(z.activity, std::min(amount, limit));
    return true;
}

void provoke_undead(Entity& e, contracts::PlayerKey player) {
    if (e.kind == EntityKind::zombified_piglin) {
        // A hit before the first tick has no distinct attack timestamp.
        if (!e.tick_count) return;
        auto& mood = e.piglin();
        if (mood.angry_at != player) mood = {.angry_at = player, .pending = true};
    }
    auto& a = e.undead().activity;
    a.target = player;
    a.victim = {};
    a.unseen = a.search_delay = a.waypoint = 0;
}

void apply_undead_wound(Entity& target, const Entity& next) {
    if (next.skeleton_family()) target.skeleton() = next.skeleton();
    else target.zombie() = next.zombie();
    if (target.kind == EntityKind::zombie_villager) target.edit_resident().cooled = next.resident().cooled;
    assign_attacker(target, next.animal_attacker());
    if (next.kind == EntityKind::zombified_piglin) target.piglin() = next.piglin();
}

} // namespace circuit::gameplay::detail

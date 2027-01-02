// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <stdexcept>

namespace circuit::gameplay {

// A block a piston moves is saved where its last tick began: a column that
// unloads in the middle of a move makes that tick again when it returns
// (engine_leaves_west, engine_leaves_east).
inline void save_moving_block(BlockEntity& e, const contracts::VersionBundle& bundle) noexcept {
    if (e.kind == BlockType::moving_piston && e.progress && bundle.rules->id == contracts::portal_rules) --e.progress;
}

// Both a returning column and a player bringing back a vehicle give
// the actor a new clock. Its old route is timed against the previous one.
inline void restart_navigation_clock(Entity& e) {
    e.tick_count = 0;
    if (e.ground_roam() && !e.set_ground_roam({}))
        throw std::logic_error("invalid ground route on entity return");
}

// A real column return recreates the actor with age zero. Checkpoint
// recovery alone never passes through this transition. In 772 the
// player reference retains its remaining ticks, whereas the saved age
// of the attacking mob becomes its new timestamp. After 13 live turns
// the first report on return therefore shows 87 and -13, respectively.
inline void restart_entity_clock(Entity& e, const contracts::VersionBundle& bundle) {
    auto source = e.animal_attacker();
    const auto age = e.tick_count;
    restart_navigation_clock(e);
    e.voice = 0;
    if (e.kind == EntityKind::pig && e.animal().pig.read().boost) {
        auto& ride = e.animal().pig.edit();
        ride.boost = ride.remaining = 0;
    }
    // Age and radius persist, but the set of already exposed bodies
    // belongs to the old incarnation of this cloud.
    if (e.kind == EntityKind::area_effect_cloud) e.area_cloud().victims.clear();
    // Water drag is selected from the previous loaded turn. Anvil
    // retains motion, acceleration and launch flags but no wet bit.
    if (e.fireball_family()) e.fireball().in_water = false;
    // Only actual unload discards the old surface contact.
    if (e.spider_family()) {
        e.spider().climbing = false;
        e.spider().activity.idle_ticks = 0;
    }
    if (e.undead_family()) {
        auto& m = e.undead();
        m.spawn_guard = 0;
        m.aggressive = false;
        m.head_yaw = m.yaw;
        if (m.health && m.hurt_time) {
            m.restored_hurt = m.hurt_time;
            m.hurt_time = 0;
        }
        m.activity = {.last_hit = m.hurt_time ? m.activity.last_hit : 0.f, .arrow_fire = m.activity.arrow_fire};
        if (e.skeleton_family()) {
            auto& s = e.skeleton();
            s.draw = s.shot_delay = s.sight_ticks = 0;
            s.in_snow_time = s.conversion_time < 0 ? -1 : 140;
        } else {
            e.zombie().throw_delay = e.zombie().sight_ticks = 0;
            if (e.kind == EntityKind::zombified_piglin) {
                auto& a = e.piglin();
                a.sound_delay = a.alert_delay = 0;
                a.angry_speed = false;
            }
        }
    }
    if (e.uses_mob_payload()) {
        // Anger is persistent. The current goal and the silverfish call
        // depend on an uninterrupted run of the owning entity.
        auto& m = e.mob();
        if (m.spawn_guard) {
            m.spawn_guard = 0;
            m.activity.last_hit = 0;
        }
        m.victim = {};
        m.wake_ticks = 0;
        // A loaded copy keeps its remaining hurt animation, but starts
        // fresh target selection and has no running path to a mate.
        const auto restore_wound = [&](auto& state) {
            if (m.health && m.hurt_time) {
                state.restored_hurt = m.hurt_time;
                m.hurt_time = 0;
                m.activity.last_hit = 0;
            }
        };
        if (equipped_kind(e.kind)) {
            auto& a = m.edit_equipped();
            restore_wound(a);
            a.mate = {};
            a.courtship = a.hit_window = a.graze = a.rear = a.mouth = a.dash = a.jump = a.charge = 0;
            a.saddled_jump = a.charging = a.dancing = false;
            a.music.reset(); // The jukebox position belongs to the interrupted dance.
            a.celebration = a.flee = 0;
            if (raid_actor(e.kind)) {
                a.shot_delay = a.sight = a.warmup = a.casting = 0;
                a.conjure = a.secondary = a.primary = 0;
                a.last_blind = a.wool_target = {};
            }
            a.boost = a.remaining = 0;
            a.shivering = false;
            a.aim = {};
            if (e.kind == EntityKind::elder_guardian && bundle.protocol == 769)
                std::get<contracts::ElderHome>(a.profile.data) = {};
            a.spit_delay = 0;
            a.spit_target = {};
            a.flight_goal.reset();
            a.doors = {}; // The saves do not hold them (creatures/door_rows).
            a.flight_delay = 0;
            a.descending = false;
            const auto* home = std::get_if<contracts::HappyGhastData>(&a.profile.data);
            a.standing_player = home && !a.profile.young() && home->still > 0;
        }
        if (e.kind == EntityKind::breeze) {
            // Persist finite memories and the current airborne destination.
            // A slide belongs to the in-memory movement controller.
            auto& b = m.edit_breeze();
            restore_wound(b);
            b.sliding = 0;
        }
        if (e.kind == EntityKind::witch) {
            auto& w = m.edit_witch();
            restore_wound(w);
            w.next_throw = w.seen = 0;
        }
        if (e.kind == EntityKind::villager) {
            auto& v = e.edit_resident();
            restore_wound(v);
            v.stop_courtship();
            v.stock_day.reset();
            // The saved brain keeps golem_detected_recently and its remaining
            // ticks (f_villager1 in both official Anvil worlds).
            v.panic = v.assignment = 0;
            v.skipped_jobs = 0;
            v.gift_delay = 0; // The saves do not hold the wait (villages/hero_breaks).
            v.returning_home = false;
            v.doors = {};
            v.promotion = v.refusal = 0;
        }
        if (e.kind == EntityKind::cat) {
            auto& cat = m.edit_cat();
            restore_wound(cat);
            cat.mate = {};
            cat.courtship = cat.follow_delay = cat.flee_ticks = 0;
            cat.sitting_pose = cat.profile.sitting && cat.profile.owner.has_value();
            cat.crouching = cat.sprinting = false;
        }
        if (e.fire_mob()) {
            auto& a = m.edit_airborne();
            if (m.health && m.hurt_time) {
                a.restored_hurt = m.hurt_time;
                m.hurt_time = 0;
                m.activity.last_hit = 0;
            }
            a = AirborneAttack{.power = a.power, .restored_hurt = a.restored_hurt,
                               .speed_attribute = a.speed_attribute, .cooled = a.cooled};
        }
        if (e.kind == EntityKind::warden) {
            // Blackboard cooldowns, suspects and the pending vibration
            // travel with the entity. Ongoing attack animations do not.
            auto& state = m.warden.edit();
            if (state.action != WardenAction::emerge) {
                state.action = WardenAction::idle;
                state.action_ticks = 0;
            }
            state.disturbance = {};
            state.disturbance_ticks = state.visible_anger = 0;
        }
        if (e.kind == EntityKind::enderman) {
            m.enderman = {.carried = m.enderman.carried, .restored_hurt = m.enderman.restored_hurt};
            if (m.health && m.hurt_time) {
                m.enderman.restored_hurt = m.hurt_time;
                m.hurt_time = 0;
                m.activity.last_hit = 0;
            }
        }
        m.slime.jump_delay = m.slime.turn_delay = 0;
        m.activity.target = {};
        m.activity.attack_delay = m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
        m.activity.idle_ticks = 0;
    }
    // In 769 these families have no player reference in the
    // saved entity. An ordinary checkpoint never enters this path.
    if (bundle.rules && bundle.rules->id == contracts::portal_rules && bundle.protocol == 769) {
        if (e.has_ground_body()) e.hostile_mob().player_credit = 0;
        else if (e.undead_family()) e.undead().player_credit = 0;
        else if (e.kind == EntityKind::endermite) e.endermite().player_credit = 0;
        else if (e.fish_family()) e.fish().player_credit = 0;
        else if (animal_species(e.kind)) e.animal().player_credit = 0;
        if (source.live_769) {
            if (!e.set_animal_attacker({.mob_stamp = source.mob_stamp}))
                throw std::logic_error("invalid 769 attacker on entity return");
            return;
        }
    }
    if (!source.player && !source.mob) return;
    if (source.player) source.player_stamp = -static_cast<std::int32_t>(source.player_age(age));
    if (source.mob && !source.loading) source.mob_stamp = source.elapsed(age);
    source.loading = false;
    source.previous_stamp = 0;
    if (!e.set_animal_attacker(source)) throw std::logic_error("invalid attack clocks on entity return");
}

} // namespace circuit::gameplay

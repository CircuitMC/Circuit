// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "boat.hpp"
#include "cramming.hpp"
#include "crowding.hpp"
#include "footsteps.hpp"
#include "grudge.hpp"
#include <bit>
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/rules.hpp>
#include "animal_attacker.hpp"
#include "animal_environment.hpp"
#include "animal_resistance.hpp"
#include "plate_internal.hpp"
#include "rider_stack.hpp"
#include "mount.hpp"
#include "leash.hpp"
#include "entity_travel.hpp"
#include "universal_anger.hpp"
#include "voices.hpp"

namespace circuit::gameplay::animal {
void check_cauldron(RuleContext&, contracts::EntityId, contracts::Vec3 opening);
}

namespace circuit::gameplay::detail {

// slot counts all entries in this level's sealed opening list, even if
// an earlier actor removes one of them. A newborn has no slot until the
// next tick. started belongs to the logical server, not the checkpoint.
struct EntityTurn {
    std::uint64_t slot;
    contracts::Tick started;
};

[[nodiscard]] inline bool active_in_level(const Entity& e, std::string_view rules,
                                          contracts::DimensionId level, bool habitat) noexcept {
    if (e.kind == EntityKind::pig && rules != contracts::portal_rules) return false;
    if (!e.has_breeding_activity()) return e.has_active_kind(rules);
    if (!habitat && e.animal().activity.wild()) return false;
    return rules == contracts::portal_rules && breeding_host(e.kind, e.animal().activity.origin, level);
}

void run_breeding_turn(RuleContext&, contracts::EntityId, EntityTurn);

inline void run_actor_turn(RuleContext& ctx, contracts::EntityId id, EntityTurn turn) {
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        cram(ctx, id);
        if (!ctx.peek_entity(id)) return;
        forgive(ctx, id);
        footsteps::mob_step(ctx, id);
        if (const auto* e = ctx.peek_entity(id); e && e->leash() && !e->returns && e->last_tick != ctx.now())
            leads::advance(ctx, id);
        if (const auto* e = ctx.peek_entity(id); e && (animal_species(e->kind) || e->kind == EntityKind::endermite)) {
            if (e->last_tick == ctx.now()) return;
            const auto opening = e->position;
            if (!e->returns) {
                animal::check_breathing(ctx, *e);
                // A lethal hit can add drops and move the entity table.
                e = ctx.peek_entity(id);
            }
            if (e->kind != EntityKind::endermite &&
                (e->has_breeding_activity() || e->animal().fixed_motion() || e->animal_traits().held_motion ||
                 e->animal().timers.arrow_fire || !e->animal_effects().empty() || animal::in_void(ctx, *e)))
                run_breeding_turn(ctx, id, turn);
            else run_entity(ctx, id);
            if (const auto* after = ctx.peek_entity(id); after && after->last_tick == ctx.now()) {
                const auto attacker = after->animal_attacker();
                const auto next_source = attacker.present() ? advance_attacker(*after) : attacker;
                const auto profile = after->animal_effect_profile();
                auto next_profile = profile;
                next_profile.expired_poison.reset();
                if (profile.high_hit && !protected_creature(*after)) next_profile.high_hit = 0;
                if (profile.detached && !profile.has_speed(after->animal_effects())) next_profile.speed_base = true;
                const bool hurt = after->kind != EntityKind::endermite && after->animal().restored_hurt;
                const auto traits = after->animal_traits();
                auto next_traits = traits;
                if (traits.mobile && traits.angles()) {
                    // AI resets the loaded pitch on its first successful
                    // turn. Keep a signed yaw until steering changes it.
                    next_traits.pitch = 0;
                    const auto& brain = after->animal().activity;
                    if (brain.walking() && brain.yaw_bits() != std::bit_cast<std::uint32_t>(traits.steering_yaw()))
                        next_traits.yaw = 0;
                }
                if (traits.held_motion && after->animal().no_gravity && after->velocity == contracts::Vec3{} &&
                    !after->fall_distance) next_traits.held_motion = false;
                if (hurt || next_source != attacker || next_profile != profile || next_traits != traits) {
                    auto& live = *ctx.entity(id);
                    if (hurt) --live.animal().restored_hurt;
                    if (next_source != attacker) assign_attacker(live, next_source);
                    if (next_profile != profile && !live.set_animal_effect_profile(next_profile))
                        throw std::logic_error("invalid animal profile transition");
                    if (next_traits != traits && !live.set_animal_traits(next_traits))
                        throw std::logic_error("invalid animal motion transition");
                }
                animal::check_floor(ctx, *ctx.peek_entity(id), opening);
                animal::check_cauldron(ctx, id, opening);
                // A lethal contact can insert items and experience.
                check_animal_plates(ctx, *ctx.peek_entity(id));
                const auto* current = ctx.peek_entity(id);
                if (current && current->kind == EntityKind::pig) {
                    const auto& ride = current->animal().pig.read();
                    if (ride.rider != contracts::PlayerKey{}) {
                        auto& pig = *ctx.entity(id);
                        if (ride.remaining && mounts::steered(ctx, pig)) --pig.animal().pig.edit().remaining;
                        mounts::sync(ctx, pig);
                    }
                }
            }
            return;
        }
    }
    run_entity(ctx, id);
}

// The engine gives everything that rides the entity its turn right after this
// one (boat_seats, full_carts_meet).
inline void run_entity_turn(RuleContext& ctx, contracts::EntityId id, EntityTurn turn) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return run_actor_turn(ctx, id, turn);
    travel::open_turn(ctx, id);
    const auto* e = ctx.peek_entity(id);
    if (!e || e->last_tick == ctx.now()) return;
    const auto start = e->position;
    const bool carries = !e->aboard.read().seats.empty(); // who boards later sits down at once
    if (e->kind == EntityKind::item && !e->leash()) {
        run_entity(ctx, id);
    } else {
        voices::speak(ctx, id);
        share_anger(ctx, id);
        run_actor_turn(ctx, id, turn);
        press(ctx, id);
    }
    travel::close_turn(ctx, id, start);
    // A rider ends its turn in its seat, also a still one whose turn moves
    // nothing: whoever sat down beside it has moved that seat (boat_kinds).
    if (const auto hull = ctx.vehicle_of(id); hull.value)
        if (const auto* carrier = ctx.peek_entity(hull); carrier && (carrier->is_vehicle() || stacks::aboard(*carrier, id)))
            boats::follow(ctx, id);
    if (carries) stacks::sync(ctx, id);
}

} // namespace circuit::gameplay::detail

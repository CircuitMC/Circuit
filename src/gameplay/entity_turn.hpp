// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/rules.hpp>
#include "animal_attacker.hpp"
#include "animal_resistance.hpp"
#include "plate_internal.hpp"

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
    if (e.kind == EntityKind::pig &&
        (rules != contracts::portal_rules || (level != contracts::DimensionId::overworld && !e.has_breeding_activity())))
        return false;
    if (!e.has_breeding_activity()) return e.has_active_kind(rules);
    if (!habitat && e.animal().activity.wild()) return false;
    return rules == contracts::portal_rules && breeding_host(e.kind, e.animal().activity.origin, level);
}

void run_breeding_turn(RuleContext&, contracts::EntityId, EntityTurn);

inline void run_entity_turn(RuleContext& ctx, contracts::EntityId id, EntityTurn turn) {
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        if (const auto* e = ctx.peek_entity(id); e && (animal_species(e->kind) || e->kind == EntityKind::endermite)) {
            if (e->last_tick == ctx.now()) return;
            const auto opening = e->position;
            if (e->kind != EntityKind::endermite &&
                (e->has_breeding_activity() || e->animal().fixed_motion() ||
                 e->animal().timers.arrow_fire || !e->animal_effects().empty()))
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
                if (hurt || next_source != attacker || next_profile != profile) {
                    auto& live = *ctx.entity(id);
                    if (hurt) --live.animal().restored_hurt;
                    if (next_source != attacker) assign_attacker(live, next_source);
                    if (next_profile != profile && !live.set_animal_effect_profile(next_profile))
                        throw std::logic_error("invalid animal profile transition");
                }
                animal::check_cauldron(ctx, id, opening);
                // A lethal contact can insert items and experience.
                check_animal_plates(ctx, *ctx.peek_entity(id));
            }
            return;
        }
    }
    run_entity(ctx, id);
}

} // namespace circuit::gameplay::detail

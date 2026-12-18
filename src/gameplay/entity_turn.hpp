// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/rules.hpp>

namespace circuit::gameplay::detail {

// slot counts all entries in this level's sealed opening list, even if
// an earlier actor removes one of them. A newborn has no slot until the
// next tick. started belongs to the logical server, not the checkpoint.
struct EntityTurn {
    std::uint64_t slot;
    contracts::Tick started;
};

[[nodiscard]] inline bool active_in_level(const Entity& e, std::string_view rules,
                                          contracts::DimensionId level) noexcept {
    if (animal_species(e.kind) && e.matches_kind() && e.animal().food_follow.present()) return false;
    if (e.kind == EntityKind::pig || e.kind == EntityKind::egg || e.kind == EntityKind::experience_bottle ||
        e.kind == EntityKind::ender_pearl || e.kind == EntityKind::endermite) return false;
    if (!e.has_breeding_activity()) return e.has_active_kind(rules);
    if (e.animal().activity.flock_walking()) return false;
    return rules == contracts::portal_rules && level == contracts::DimensionId::overworld;
}

void run_breeding_turn(RuleContext&, contracts::EntityId, EntityTurn);

inline void run_entity_turn(RuleContext& ctx, contracts::EntityId id, EntityTurn turn) {
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        if (const auto* e = ctx.peek_entity(id); e && e->has_breeding_activity()) {
            if (e->last_tick != ctx.now()) run_breeding_turn(ctx, id, turn);
            return;
        }
    }
    run_entity(ctx, id);
}

} // namespace circuit::gameplay::detail

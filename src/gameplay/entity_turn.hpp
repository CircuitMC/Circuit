// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/rules.hpp>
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
    if (e.kind == EntityKind::pig && (rules != contracts::portal_rules || level != contracts::DimensionId::overworld))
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

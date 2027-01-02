// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <functional>
#include <vector>

namespace circuit::gameplay::detail {

// Only for searches restricted to kinds with ordinary feet-cell bounds.
std::vector<EntityId> fixed_bodies_intersecting(RuleContext& ctx, const physics::Aabb& area);
// Only those the filter accepts. It is asked before the box and must change nothing.
std::vector<EntityId> fixed_bodies_intersecting(RuleContext& ctx, const physics::Aabb& area, const std::function<bool(const Entity&)>& wanted);

inline bool wide_kind(const Entity& e, bool dragon_parts) {
    return e.kind == EntityKind::giant || e.hanging() || e.slime_family() || e.kind == EntityKind::shulker ||
           e.kind == EntityKind::phantom || e.kind == EntityKind::wither ||
           (dragon_parts && e.kind == EntityKind::ender_dragon);
}

// So can any kind with the scale attribute, of at most 16.
inline bool needs_wide_search(const Entity& e, bool dragon_parts) { return wide_kind(e, dragon_parts) || creature_size(e) > 1.f; }

// The reach and the height of the largest body, a ghast of scale 16.
inline constexpr int widest_reach = 34, widest_height = 67;

// A slime can span 66.04 blocks. Keep the original feet-cell filter for
// fixed bodies and widen the search for size-bearing actors. The caller
// still performs the narrow collision or distance test in entity ID order.
inline std::vector<EntityId> body_candidates(RuleContext& ctx, BlockPos low, BlockPos high,
                                             bool dragon_parts = false) {
    if (!ctx.has_wide_bodies(dragon_parts)) return ctx.entities_in_cells(low, high);
    constexpr int radius = widest_reach, height = widest_height;
    auto ids = ctx.entities_in_cells({low.x - radius, low.y - height, low.z - radius},
                                     {high.x + radius, high.y + (dragon_parts ? radius : 2), high.z + radius});
    std::erase_if(ids, [&](EntityId id) {
        const auto* e = ctx.peek_entity(id);
        if (!e) return true;
        if (needs_wide_search(*e, dragon_parts)) return false;
        const auto p = contracts::block_of(e->position);
        return p.x < low.x || p.x > high.x || p.y < low.y || p.y > high.y || p.z < low.z || p.z > high.z;
    });
    return ids;
}
} // namespace circuit::gameplay::detail

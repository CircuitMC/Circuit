// SPDX-License-Identifier: AGPL-3.0-only
#include "cramming.hpp"
#include "animal_environment.hpp"
#include "internal.hpp"
#include "team_rules.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::detail {
using namespace contracts;
namespace {
// Armor stands, bats and everything without a mind of its own do not count,
// except minecarts and boats.
bool takes_room(RuleContext& ctx, const Entity& e) {
    if (e.kind == EntityKind::minecart || e.kind == EntityKind::boat) return true;
    return e.kind != EntityKind::bat && animal::woundable(e) && !player::on_ladder(ctx, e.position);
}
} // namespace

bool crammed(RuleContext& ctx, const physics::Aabb& box, EntityId self, PlayerKey player, entity::Uuid id) {
    const auto limit = ctx.game_rule("maxEntityCramming");
    if (limit <= 0) return false;
    // Reaches the feet of any other body up to 6 wide and 6 high.
    constexpr double reach = 3;
    const auto low = block_of({box.min_x - reach, box.min_y - 2 * reach, box.min_z - reach});
    const auto high = block_of({box.max_x + reach, box.max_y, box.max_z + reach});
    const auto bodies = ctx.entities_in_cells(low, high);
    const auto needed = static_cast<std::size_t>(limit);
    const auto collides = [&](auto other) {
        return player != PlayerKey{} ? team_rules::collides(ctx, player, other) : team_rules::collides(ctx, id, other);
    };
    std::size_t met{};
    for (const auto other : bodies) {
        if (met >= needed) break; // a crowd costs each member only so much
        if (other == self) continue;
        const auto* e = ctx.peek_entity(other);
        if (e && entity_box(*e).intersects(box) && takes_room(ctx, *e) && collides(e->uuid)) ++met;
    }
    if (met >= needed) return ctx.random_int(4) == 0;
    // Only players whose own box can reach this one.
    const auto people = ctx.presences_between({box.min_x - .5, box.min_y - 2, box.min_z - .5}, {box.max_x + .5, box.max_y, box.max_z + .5});
    if (met + people.size() < needed) return false;
    for (const auto& p : people) {
        if (met >= needed) break;
        if (p.player == player || p.spectator) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (inv && inv->avatar && !inv->avatar->living.dead && physics::box_at(p.position, 0.6, 1.8).intersects(box) &&
            !player::on_ladder(ctx, p.position) && collides(p.player)) ++met;
    }
    return met >= needed && ctx.random_int(4) == 0;
}

void cram(RuleContext& ctx, EntityId id) {
    const auto* e = ctx.peek_entity(id);
    if (!e || e->returns || e->kind == EntityKind::bat || !animal::woundable(*e) || player::on_ladder(ctx, e->position)) return;
    if (!crammed(ctx, entity_box(*e), id, {}, e->uuid)) return;
    const auto plan = operation::damage(ctx, {{id, e->uuid.high, e->uuid.low, ctx.dimension()}, cramming_wound, "minecraft:cramming"});
    if (plan && plan->apply && plan->success) plan->apply();
}
} // namespace circuit::gameplay::detail

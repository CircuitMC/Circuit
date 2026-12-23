// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_environment.hpp"
#include "animal_resistance.hpp"
#include "player_internal.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/player.hpp>
#include <optional>

// `damage`: the wound a named damage type would leave, without a source.
// The reply depends on whether the wound lands, so that is decided first.
namespace circuit::gameplay::operation {
using namespace contracts;
namespace {
std::optional<Harm> harm(std::string_view type) {
    // The variants without a source come last and win over those that a
    // projectile or an attacker reports.
    for (std::uint8_t i = harm_count; i-- > 0;)
        if (player::damage_type(static_cast<Harm>(i)) == type) return static_cast<Harm>(i);
    return {};
}

Planned hurt_user(RuleContext& ctx, const DamageAction& op, const PlayerInventory& user) {
    const auto cause = harm(op.type);
    if (!cause) return refused(OperationFault::unsupported);
    if (user.avatar->living.dead || user.avatar->awaiting_credits) return refused(OperationFault::missing);
    if (!player::vulnerable(ctx, user, *user.avatar, *cause, op.amount)) return refused(OperationFault::invulnerable);
    Plan plan{true, 1};
    plan.apply = [&ctx, level = op.target.level, key = user.player, cause = *cause, amount = op.amount] {
        const CommandActorLevel scope(ctx, level);
        auto& live = ctx.player(key);
        player::hit(ctx, live, *live.avatar, cause, amount);
        live.profile.enter();
        if (live.avatar->living.dead) ctx.remove_dead_player(key);
    };
    return plan;
}
} // namespace

Planned damage(RuleContext& ctx, const DamageAction& op) {
    const CommandActorLevel scope(ctx, op.target.level);
    const auto* body = find_body(ctx, op.target);
    const auto* user = find_user(ctx, op.target);
    if (!body && !user) return refused(OperationFault::missing);
    // Attackers and a place of origin change the knockback, the death message
    // and the credit. None of that has a rule here yet.
    if (op.direct || op.cause || op.at) return refused(OperationFault::unsupported);
    if (user) return hurt_user(ctx, op, *user);
    const auto wound = animal::named_wound(op.type);
    if (!wound || !animal::woundable(*body)) return refused(OperationFault::unsupported);
    if (!animal::vulnerable(ctx, *body, *wound, op.amount)) return refused(OperationFault::invulnerable);
    Plan plan{true, 1};
    plan.apply = [&ctx, level = op.target.level, id = body->id, wound = *wound, amount = op.amount] {
        const CommandActorLevel inside(ctx, level);
        animal::wound(ctx, id, wound, amount);
    };
    return plan;
}
} // namespace circuit::gameplay::operation

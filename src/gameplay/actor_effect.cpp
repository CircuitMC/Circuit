// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/living.hpp>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using namespace contracts;

bool accepts(const Entity& actor, const ActorEffect& op) {
    if (dying_actor(actor) || (!animal_species(actor.kind) && !actor.ground_hunter() && !actor.fish_family()))
        return false;
    if (!op.duration) return true;
    if (actor.kind == EntityKind::wither) return false;
    if (actor.undead_effects() && (op.id == 9 || op.id == 18)) return false;
    if (actor.kind == EntityKind::wither_skeleton && op.id == 19) return false;
    if (actor.spider_family() && op.id == 18) return false;
    return true;
}

struct Applied {
    BoundActor target;
    LivingState next;
};

void publish(RuleContext& ctx, Applied& operation) {
    const auto& target = operation.target;
    const CommandActorLevel scope(ctx, target.level);
    if (!target.id.value) {
        auto& user = ctx.player({target.high, target.low});
        user.avatar->living = std::move(operation.next);
        user.profile.enter();
        return;
    }
    auto& live = *ctx.entity(target.id);
    if (!live.set_splash_effects(std::move(operation.next.effects)))
        throw std::logic_error("effect changed after admission");
    ctx.record(TraceKind::command_effect, block_of(live.position), live.id.value, live.last_tick == ctx.now());
}
} // namespace

std::optional<EffectPlan> plan_effect(RuleContext& ctx, std::span<const BoundActor> targets, const ActorEffect& op) {
    static_assert(effects::count == 39);
    auto writes = std::make_shared<std::vector<Applied>>();
    std::int32_t affected{};
    for (const auto& target : targets) {
        const CommandActorLevel scope(ctx, target.level);
        LivingState state;
        if (!target.id.value) {
            const PlayerKey key{target.high, target.low};
            const auto* inv = ctx.peek_player(key);
            if (!inv || !inv->avatar || inv->avatar->dimension != target.level || inv->avatar->awaiting_credits ||
                !ctx.presence_of(key)) return {};
            if (inv->avatar->living.dead) continue;
            state = inv->avatar->living;
        } else {
            const auto* actor = ctx.peek_entity(target.id);
            if (!actor || actor->uuid.high != target.high || actor->uuid.low != target.low) return {};
            if (!accepts(*actor, op)) continue;
            state.effects = actor->animal_effects();
        }
        // A hidden layer can change even when the visible layer does
        // not. Return only the number whose visible effect changed.
        const auto old = state.effects;
        if (op.duration)
            affected += living::give(state, op.id, {op.amplifier, op.duration, false, !op.hidden, !op.hidden});
        else if (op.id == ActorEffect::clear_all) affected += living::clear(state, std::nullopt);
        else affected += living::clear(state, op.id);
        if (old == state.effects) continue;
        if (!target.id.value) living::finish_tick(state);
        if (!living::valid_effects(state.effects)) return {};
        writes->push_back({target, std::move(state)});
    }
    return EffectPlan{affected, [&ctx, writes] {
        for (auto& op : *writes) publish(ctx, op);
    }};
}
} // namespace circuit::gameplay::detail

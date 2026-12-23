// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/rules.hpp>

namespace circuit::gameplay {

// The active level also owns its own block cursor, random sequences and
// trace dimension. Never carry block references across a scope boundary.
class CommandActorLevel {
public:
    CommandActorLevel(RuleContext& context, contracts::DimensionId target) noexcept
        : ctx(context), source(ctx.dimension()) {
        if (source != target) ctx.enter(target);
    }
    ~CommandActorLevel() {
        if (ctx.dimension() != source) ctx.enter(source);
    }
    CommandActorLevel(const CommandActorLevel&) = delete;
    CommandActorLevel& operator=(const CommandActorLevel&) = delete;
private:
    RuleContext& ctx;
    contracts::DimensionId source;
};

// UUID lookup can still return a dying body. A selector such as @e
// stops matching it as soon as the lethal hit has been applied.
[[nodiscard]] inline bool dying_actor(const Entity& e) noexcept {
    if (animal_species(e.kind)) return e.animal_health() <= 0;
    if (e.undead_family()) return e.undead().health <= 0;
    if (e.has_ground_body()) return e.hostile_mob().health <= 0;
    if (e.fish_family()) return e.fish().health <= 0;
    if (e.kind == EntityKind::endermite) return e.endermite().health <= 0;
    if (e.kind == EntityKind::ender_dragon) return e.dragon().health <= 0;
    return false;
}

namespace detail {
struct EffectPlan {
    std::int32_t changed{};
    std::function<void()> apply;
};
[[nodiscard]] std::optional<EffectPlan> plan_effect(RuleContext&, std::span<const contracts::BoundActor>,
                                                    const contracts::ActorEffect&);
[[nodiscard]] contracts::Result<std::function<void()>> plan_discard(RuleContext&, EntityId);
}
namespace animal {
[[nodiscard]] contracts::Result<std::function<void()>> plan_kill(RuleContext&, std::span<const contracts::BoundActor>);
}
} // namespace circuit::gameplay

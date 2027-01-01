// SPDX-License-Identifier: AGPL-3.0-only
#include "reinforcements.hpp"
#include "hostile.hpp"
#include "internal.hpp"
#include "monster_spawn.hpp"
#include "zombie.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::AttributeKey;

// What a call costs, for the caller each time and for the newcomer once.
bool charge(Entity& body, std::string_view id) {
    const auto& own = body.saved_attributes();
    double amount = -.05f;
    if (const auto* entry = own.find(AttributeKey::spawn_reinforcements))
        for (const auto& m : entry->modifiers) if (m.id == id) amount += m.amount;
    auto next = own.with_modifier(AttributeKey::spawn_reinforcements,
                                  {std::string(id), amount, contracts::AttributeOperation::add_value});
    return next && body.set_saved_attributes(std::move(*next));
}
} // namespace

// A second, worse wound and a fatal one, even by /kill, call as well.
// creatures/reinforcements and creatures/reinforcement_places on both
// releases: each axis is 0 or 7 to 40 blocks away, the place must suit a
// natural birth, and no player may be within 7 blocks of it.
void call_reinforcements(RuleContext& ctx, EntityId id, bool attacked, Aim before, contracts::PlayerKey by) {
    const auto* caller = ctx.peek_entity(id);
    if (!caller || !caller->zombie_family() || caller->kind == EntityKind::drowned ||
        ctx.difficulty() != 3 || ctx.bundle().rules->id != contracts::portal_rules || !ctx.game_rule("doMobSpawning")) return;
    const auto now = aim_of(*caller), aim = by != contracts::PlayerKey{} ? Aim{by} : now ? now : before;
    if (!attacked && !aim) return;
    const auto chance = caller->attribute(AttributeKey::spawn_reinforcements, caller->undead().loadout.get().reinforcements.value_or(0.));
    if (chance <= 0.) return;
    auto random = own_random(*caller);
    const bool called = random.next_float() < chance;
    const auto feet = contracts::block_of(caller->position);
    const auto kind = caller->kind;
    std::optional<BlockPos> site;
    for (int i = 0; called && !site && i < 50; ++i) {
        const auto step = [&] {
            const int far = 7 + random.next_int(34);
            return far * (random.next_int(3) - 1);
        };
        BlockPos at{feet.x + step(), feet.y, feet.z};
        at.y += step();
        at.z += step();
        if (spawning::reinforcement_site(ctx, kind, at)) site = at;
    }
    keep_random(*ctx.entity(id), random);
    if (!site || !ctx.can_spawn_linked(1)) return;
    Entity body{kind};
    body.position = {static_cast<double>(site->x), static_cast<double>(site->y), static_cast<double>(site->z)};
    prepare_undead(ctx, body);
    if (!charge(body, "minecraft:reinforcement_callee_charge") || !charge(*ctx.entity(id), "minecraft:reinforcement_caller_charge"))
        throw std::logic_error("cannot keep the cost of a call");
    auto& goal = body.undead().activity;
    goal.target = aim.target;
    goal.victim = aim.victim;
    // The caller's wound makes its kin angry as well.
    if (kind == EntityKind::zombified_piglin && goal.target != contracts::PlayerKey{}) begin_anger(body, goal.target);
    const auto spawned = ctx.spawn_entity(body);
    record_spawn(ctx, spawned, *ctx.peek_entity(spawned));
}

} // namespace circuit::gameplay::detail

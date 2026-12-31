// SPDX-License-Identifier: AGPL-3.0-only
#include "wither_rose.hpp"
#include "animal_attacker.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>

namespace circuit::gameplay::detail::roses {
namespace {
using contracts::PlayerKey;

constexpr effects::Level touch_level{0, 40};

std::uint8_t wither_effect() {
    static const auto id = effects::id("wither").value();
    return id;
}

PlayerKey key(entity::Uuid id) { return {id.high, id.low}; }

const Entity* wither(RuleContext& ctx, entity::Uuid id) {
    const auto* actor = id == entity::Uuid{} ? nullptr : ctx.find_actor(id);
    return actor && actor->kind == EntityKind::wither ? actor : nullptr;
}
} // namespace

bool is_rose(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto block = registry::block_of(s.registry_state());
    return block && registry::game_name(*block) == "wither_rose";
}

void touch(RuleContext& ctx, contracts::EntityId id) {
    const auto* body = ctx.peek_entity(id);
    if (!body || !ctx.difficulty() || !withers(body->kind) || !animal::accepts_arrow(*body) ||
        (body->has_ground_body() && body->hostile_mob().invulnerable) ||
        (body->fish_family() && body->fish().invulnerable)) return;
    LivingState list;
    list.effects = body->animal_effects();
    if (living::give(list, wither_effect(), touch_level) && !ctx.entity(id)->set_splash_effects(std::move(list.effects)))
        throw std::logic_error("invalid effect of a wither rose");
}

void touch(RuleContext& ctx, PlayerAvatar& p) {
    // A creative player gets the effect, which then does no harm.
    if (!ctx.difficulty() || p.game_mode == 3 || p.living.dead) return;
    living::give(p.living, wither_effect(), touch_level);
}

entity::Uuid wither_behind(RuleContext& ctx, const Entity& source) {
    if (source.kind == EntityKind::wither) return source.uuid;
    if (source.kind != EntityKind::wither_skull) return {};
    const auto owner = source.fireball().owner;
    return wither(ctx, owner) ? owner : entity::Uuid{};
}

void wounded(RuleContext& ctx, contracts::EntityId id, const Entity& source) {
    const auto* body = ctx.peek_entity(id);
    if (!body || !animal::accepts_arrow(*body)) return;
    const auto prior = body->animal_attacker();
    if (prior.player) return;
    const auto by = wither_behind(ctx, source);
    if (by == entity::Uuid{}) {
        const bool creature = source.uses_mob_payload() || source.undead_family() || source.has_ground_body();
        if (creature && claimed(ctx, *body)) assign_attacker(*ctx.entity(id), {.mob_stamp = static_cast<std::int32_t>(body->tick_count)});
        return;
    }
    AnimalAttacker next;
    next.owner = key(by);
    next.mob = true;
    next.live_769 = ctx.bundle().protocol == 769;
    next.mob_stamp = static_cast<std::int32_t>(body->tick_count);
    assign_attacker(*ctx.entity(id), next);
}

bool claimed(RuleContext& ctx, const Entity& body) {
    const auto source = body.animal_attacker();
    return source.mob && !source.player && wither(ctx, {source.owner.hi, source.owner.lo});
}

bool claimed(RuleContext& ctx, const PlayerInventory& inv) {
    const auto& last = inv.profile.contact;
    return !last.credit && wither(ctx, last.attacker);
}

void grow(RuleContext& ctx, contracts::Vec3 feet) {
    const auto block = registry::find_block(ctx.bundle().schema.content_release, "wither_rose");
    if (!block) return;
    const auto rose = BlockState::registered(registry::block(*block).default_state);
    const auto cell = contracts::block_of(feet);
    if (ctx.game_rule("mobGriefing") && contracts::within_border(cell) && ctx.world().contains_y(cell.y) &&
        ctx.block(cell).is_air() && supported_at(ctx, cell, rose)) {
        set_block(ctx, cell, rose);
        return;
    }
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return;
    const auto x = ctx.random_double() * .2 - .1;
    const auto z = ctx.random_double() * .2 - .1;
    spawn_dropped(ctx, cell, feet, {x, .2, z}, {items::wither_rose, 1}, 0);
}

} // namespace circuit::gameplay::detail::roses

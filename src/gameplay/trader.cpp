// SPDX-License-Identifier: AGPL-3.0-only
#include "trader.hpp"
#include "internal.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail::trader {
using namespace contracts;
namespace {
void cue(RuleContext& ctx, const Entity& who, TraceKind kind) {
    if (!who.mob().silent) ctx.record(kind,block_of(who.position),who.id.value);
}

void finish(RuleContext& ctx, Entity& actor, bool milk) {
    LivingState state;
    if (!milk) {
        state.effects = actor.animal_effects();
        living::give(state,effects::id("invisibility").value(),{0,3600});
    }
    if (!actor.set_splash_effects(std::move(state.effects))) throw std::logic_error("invalid trader effect");
    auto& p = actor.mob().edit_equipped().profile;
    p.gear[0] = {};
    p.drop[0] = 0;
    cue(ctx,actor,milk ? TraceKind::trader_reveal : TraceKind::trader_hide);
}

double danger(EntityKind kind) {
    using enum EntityKind;
    switch (kind) {
    case zombie: case zombie_villager: case husk: case drowned: case vex: return 8.;
    case zoglin: case evoker: case vindicator: case illusioner: return 12.;
    case pillager: case ravager: return 15.;
    default: return 0.;
    }
}

std::optional<Vec3> avoid(RuleContext& ctx, const Entity& actor) {
    const auto pos = actor.position;
    double closest = 16.;
    std::optional<Vec3> target;
    for (auto id : entities_intersecting(ctx,entity_box(actor).inflate(16.,4.,16.))) {
        const auto* mob = ctx.peek_entity(id);
        if (!mob || mob->returns || !danger(mob->kind)) continue;
        const auto p = mob->position;
        const auto d = std::hypot(pos.x-p.x,pos.z-p.z);
        if (d >= closest || d > danger(mob->kind)) continue;
        const Vec3 away = d < .001 ? Vec3{pos.x+8.,pos.y,pos.z} :
            Vec3{pos.x+8.*(pos.x-p.x)/d,pos.y,pos.z+8.*(pos.z-p.z)/d};
        if (!within_border(away)) continue;
        target = away;
        closest = d;
    }
    return target;
}
} // namespace

bool customer(RuleContext& ctx, EntityId id) {
    for (const auto& user : ctx.presences()) {
        const auto* p = ctx.peek_player(user.player);
        if (p && p->merchant.read().target == id) return true;
    }
    return false;
}

void advance(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    if (!m.health) return;
    stock(ctx,actor);
    auto& a = m.edit_equipped();
    if (a.market.read().refusal) --a.market.edit().refusal;
    if (m.no_ai) return;
    auto& hand = a.profile.gear[0];
    if (a.drink) {
        const bool milk = hand.item == items::milk_bucket;
        if (!milk && hand.item != items::potion) {
            a.drink = 0;
            return;
        }
        if (!(--a.drink % 4)) cue(ctx,actor,milk ? TraceKind::trader_milk : TraceKind::trader_drink);
        if (!a.drink) finish(ctx,actor,milk);
        return;
    }
    if (!hand.empty() || customer(ctx,actor.id)) return;
    const auto& active = actor.animal_effects();
    const bool invisible = std::ranges::find(active,effects::id("invisibility").value(),&effects::Effect::id) != active.end();
    const bool night = ctx.dimension() == DimensionId::overworld && ctx.sky().darken >= 4;
    if (night == invisible) return;
    if (night) {
        const auto* game = ctx.data();
        if (!game || !game->with_potion) return;
        auto patch = game->with_potion({},"minecraft:invisibility");
        if (!patch) return;
        hand = {items::potion,1};
        hand.components = std::move(*patch);
    } else hand = {items::milk_bucket,1};
    a.profile.drop[0] = 0;
    a.drink = 32;
}

std::optional<Vec3> goal(RuleContext& ctx, Entity& actor) {
    if (actor.mob().equipped().drink || customer(ctx,actor.id)) return actor.position;
    if (auto run = avoid(ctx,actor)) return run;
    auto& t = wildlife::as<wildlife::WanderingTrader>(actor.mob().edit_equipped().profile);
    if (t.has_target) {
        const Vec3 point{t.target.x+.5,double(t.target.y),t.target.z+.5};
        if (std::hypot(actor.position.x-point.x,actor.position.z-point.z) > 2.) return point;
        t.has_target = false;
        t.target = {};
    }
    return {};
}
} // namespace circuit::gameplay::detail::trader

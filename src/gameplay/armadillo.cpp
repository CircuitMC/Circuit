// SPDX-License-Identifier: AGPL-3.0-only
#include "armadillo.hpp"
#include "internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::detail::armadillos {
using namespace contracts;
using wildlife::Armadillo;
namespace {
bool threat(RuleContext& ctx, const Entity& actor) {
    const auto zone = entity_box(actor).inflate(7., 2., 7.);
    for (const auto& user : ctx.presences()) {
        if (user.spectator || !zone.intersects(player::body(user.position,ctx.player_pose(user.player)))) continue;
        const auto* inv = ctx.peek_player(user.player);
        if (!inv || !inv->avatar || inv->avatar->dimension != ctx.dimension()) continue;
        const auto& a = *inv->avatar;
        if (!a.living.dead && survival_like(a.game_mode) && (a.sprinting || a.vehicle.value)) return true;
    }
    for (const auto id : entities_intersecting(ctx,zone)) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->returns || !other->undead_effects()) continue;
        if (other->undead_family() ? other->undead().health > 0.f : other->mob().health > 0.f) return true;
    }
    return false;
}

void reset(Armadillo& a) {
    a.state = a.peek = a.elapsed = 0;
    a.danger = -1;
    a.startled = false;
}
} // namespace

bool curled(const Entity& actor) {
    return actor.kind == EntityKind::armadillo &&
           wildlife::as<Armadillo>(actor.mob().equipped().profile).state != 0;
}

void startle(Entity& actor) {
    if (actor.kind == EntityKind::armadillo && actor.mob().health && !actor.mob().no_ai)
        wildlife::as<Armadillo>(actor.mob().edit_equipped().profile).startled = true;
}

void extinguish_alarm(Entity& actor) {
    if (actor.kind == EntityKind::armadillo)
        reset(wildlife::as<Armadillo>(actor.mob().edit_equipped().profile));
}

void advance(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    if (!m.health || m.no_ai) return;
    auto& a = wildlife::as<Armadillo>(m.edit_equipped().profile);
    const auto cue = [&](TraceKind t) {
        if (!m.silent) ctx.record(t, block_of(actor.position),actor.id.value);
    };
    auto random = own_random(actor);
    if (a.gaze <= 0) a.gaze = 150 + random.next_int(101);
    else --a.gaze;
    if (!a.scan && !actor.tick_count) a.scan = 1 + random.next_int(20);
    if (actor.leash() || ctx.vehicle_of(actor.id).value || m.activity.arrow_fire ||
        water_at(ctx,entity_box(actor)).inside || in_lava(ctx,entity_box(actor))) {
        if (a.state) cue(TraceKind::armadillo_idle);
        reset(a);
        keep_random(actor,random);
        return;
    }
    if (a.startled) {
        a.danger = 80;
        a.startled = false;
    }
    if (a.danger >= 0) --a.danger;
    if (!a.scan || !--a.scan) {
        a.scan = 5;
        if (threat(ctx,actor)) a.danger = 80;
    }
    if (a.danger < 0) {
        if (a.state) cue(TraceKind::armadillo_idle);
        reset(a);
    } else if (!a.state) {
        a.state = 1;
        a.elapsed = 1;
        cue(TraceKind::armadillo_roll);
    } else if (a.state == 1) {
        if (a.elapsed < 11) ++a.elapsed;
        else {
            a.state = 2;
            a.elapsed = 0;
            a.peek = 50 + random.next_int(100);
            cue(TraceKind::armadillo_land);
        }
    } else if (a.state == 2) {
        if (a.danger < 30) {
            a.state = 3;
            a.peek = 0;
            cue(TraceKind::armadillo_open);
        } else if (!a.peek || !--a.peek) {
            if (a.danger > 30) cue(TraceKind::armadillo_peek);
            a.peek = 50 + random.next_int(100);
        }
    } else if (a.danger >= 30) {
        a.state = 2;
        a.peek = 50 + random.next_int(100);
    }
    keep_random(actor,random);
}
} // namespace circuit::gameplay::detail::armadillos

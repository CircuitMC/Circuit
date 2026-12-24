// SPDX-License-Identifier: AGPL-3.0-only
#include "ender_eye.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "statistics.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::gameplay::detail::eyes {
using namespace contracts;
namespace {
// Sounds truncate signed coordinates to eighths. Keep the displacement
// from the floored event cell, including the upper endpoint for negatives.
std::uint64_t offset(Vec3 v) {
    const auto fraction = [](double x) {
        return static_cast<std::uint64_t>(std::trunc(x*8.) - std::floor(x)*8.);
    };
    return fraction(v.x) | (fraction(v.y) << 4) | (fraction(v.z) << 8);
}

Vec3 destination(Vec3 from, BlockPos goal) {
    const double dx = goal.x-from.x, dz = goal.z-from.z;
    const double range = std::sqrt(dx*dx + dz*dz);
    if (range <= 12.) return {double(goal.x),double(goal.y),double(goal.z)};
    return {from.x+12.*dx/range,from.y+8.,from.z+12.*dz/range};
}

float rotate(float old, float target) {
    const auto delta = std::remainder(target-old,360.f);
    const auto angle = delta >= 180.f ? delta-360.f : delta;
    return target-angle+.2f*angle;
}

void steer(Entity& e, Vec3 next, bool early) {
    auto& d = e.eye();
    auto& v = e.velocity;
    if (!d.guided && !early) return;
    const auto speed = std::sqrt(v.x*v.x + v.z*v.z);
    if (early) {
        d.yaw = rotate(d.yaw,arrow_angle(v.z,v.x));
        d.pitch = rotate(d.pitch,arrow_angle(speed,v.y));
    }
    const double dx = d.aim.x-next.x, dz = d.aim.z-next.z;
    const double dist = std::sqrt(dx*dx + dz*dz);
    const auto range = early ? double(static_cast<float>(dist)) : dist;
    // The older release holds the bearing in single precision. Rounded so,
    // recorded flights are reproduced to the last bit.
    const auto bearing = early ? double(static_cast<float>(measured_bearing<true>(dx,dz))) : std::atan2(dz,dx);
    // The first observation is still at the launch position. Each update
    // applies the previous motion before bending toward the destination.
    double horizontal = speed + .0025*(range-speed);
    if (range < 1.) {
        horizontal *= .8;
        v.y *= .8;
    }
    v.x = horizontal*std::cos(bearing);
    v.z = horizontal*std::sin(bearing);
    const auto lift = next.y < d.aim.y ? 1. : -1.;
    v.y += (lift-v.y)*(early ? double(.015f) : .015);
}
} // namespace

Result<std::function<void()>> launch(RuleContext& ctx, const PlayerUseItem& c, const PlayerInventory& inv) {
    if (ctx.bundle().rules->id != portal_rules || !c.trace_view || !inv.avatar || c.fish_bucket || c.extra ||
        (c.slot != hotbar_first+inv.avatar->held && c.slot != offhand_slot) ||
        c.survival != survival_like(inv.avatar->game_mode)) return std::unexpected(ErrorCode::not_usable);
    const auto feet = inv.avatar->position;
    const auto target = ctx.eye_site(block_of(feet));
    // The use still ends the interaction when there is no structure. Do
    // not draw a random value, change inventory or fabricate a location.
    if (!target) return [] {};
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::counter_overflow);
    const auto pose = ctx.player_pose(c.player);
    const auto shape = player::body({},pose);
    Entity shot{EntityKind::eye_of_ender};
    shot.position = {feet.x,feet.y+double(static_cast<float>(shape.max_y-shape.min_y)*.5f),feet.z};
    auto& d = shot.eye();
    d.item = inv.slots[c.slot];
    d.item.count = 1;
    d.guided = true;
    d.aim = destination(shot.position,*target);
    d.fire = ctx.bundle().protocol == 769 ? -1 : 0;
    if (!shot.supports_eye(ctx.bundle())) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx,c,feet,site=*target,shot=std::move(shot)]() mutable {
        auto random = LevelRandom(ctx.random_draws([](auto& source){return source.next_long();}));
        shot.eye().survives = random.next_int(5) != 0;
        const float pitch = .4f / (.8f+.4f*random.next_float());
        keep_random(shot,random);
        const auto id = ctx.spawn_entity(shot);
        record_spawn(ctx,id,shot);
        ctx.record(TraceKind::eye_launch,block_of(feet),id.value,std::bit_cast<std::uint32_t>(pitch),offset(feet));
        auto& player = ctx.player(c.player);
        statistics::item(ctx,player,statistics::used,items::ender_eye);
        ctx.credit(c.player,{.trigger="minecraft:used_ender_eye",
                             .numbers={{"distance",std::hypot(site.x-feet.x,site.z-feet.z)}}});
        if (c.survival) {
            auto& slot = player.slots[c.slot];
            if (!--slot.count) slot = {};
            record_slot(ctx,player,c.slot);
        }
    };
}

void turn(RuleContext& ctx, EntityId id, Entity& e) {
    const auto p = e.position, v = e.velocity;
    const Vec3 next{p.x+v.x,p.y+v.y,p.z+v.z};
    if (!within_border(next) || !entity_level(ctx, next.y)) {
        ctx.record(TraceKind::entity_removed,block_of(p),id.value,std::uint64_t(RemovalReason::fell_out_of_world));
        ctx.remove_entity(id);
        return;
    }
    const auto from = chunk_of(block_of(p)), to = chunk_of(block_of(next));
    if (from != to && !ctx.chunk_generation(to)) return;
    if (e.tick_count >= 80 && e.eye().survives && (!ctx.final_ids() || !ctx.can_spawn_linked(1))) return;
    steer(e,next,ctx.bundle().protocol == 769);
    if (e.tick_count >= 80) {
        const auto data = e.eye();
        const auto cell = block_of(next);
        const bool back = data.survives;
        ctx.record(back ? TraceKind::eye_return : TraceKind::eye_burst,cell,id.value,data.silent,offset(next));
        if (back) {
            const double x = ctx.random_float()*.2-.1, z = ctx.random_float()*.2-.1;
            spawn_dropped(ctx,cell,next,{x,.2,z},data.item,0);
        }
        ctx.record(TraceKind::entity_removed,block_of(p),id.value,std::uint64_t(RemovalReason::despawned));
        ctx.remove_entity(id);
        return;
    }
    ++e.tick_count;
    if (from != to) ctx.record(TraceKind::entity_changed_chunk,block_of(next),id.value,pack_chunk(from),pack_chunk(to));
    if (next != p) ctx.relocate_entity(id,next);
}
} // namespace circuit::gameplay::detail::eyes

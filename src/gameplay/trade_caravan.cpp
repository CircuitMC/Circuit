// SPDX-License-Identifier: AGPL-3.0-only
#include "monster_spawn.hpp"
#include "monster_habitat.hpp"
#include "village_site.hpp"
#include "trader.hpp"
#include "creeper.hpp"
#include "internal.hpp"
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::gameplay::spawning {
using namespace contracts;

bool trader_due(TraderSchedule& schedule) {
    if (--schedule.interval) return false;
    schedule.interval = 1200;
    // The stored value on the attempted minute is zero. Carry the
    // next day from that value without a second attempt at minute one.
    if (!schedule.delay) schedule.delay = 24000;
    schedule.delay = std::max(0,schedule.delay-1200);
    return schedule.delay == 0;
}

namespace {
BlockPos meeting(RuleContext& ctx, BlockPos origin) {
    auto best = origin;
    double nearest = 48.*48.;
    for (const auto p : ctx.village_sites(chunk_of({origin.x-48,origin.y,origin.z-48}),
                                          chunk_of({origin.x+48,origin.y,origin.z+48}))) {
        const auto x = double(p.x)-origin.x, y = double(p.y)-origin.y, z = double(p.z)-origin.z;
        const double distance = x*x+y*y+z*z;
        if (distance > nearest || (distance == nearest && best != origin && best < p) ||
            !ctx.world().contains_y(p.y) || !ctx.chunk_generation(chunk_of(p)) ||
            detail::village::site_name(ctx.block(p)) != "bell") continue;
        nearest = distance;
        best = p;
    }
    return best;
}

std::optional<BlockPos> site(RuleContext& ctx, std::span<const ChunkPos> ticking, LevelRandom& source,
                             BlockPos center, int range, std::span<const BlockPos> planned) {
    for (int attempt = 0; attempt < 10; ++attempt) {
        auto p = center;
        p.x += source.next_int(2*range+1) - range;
        p.z += source.next_int(2*range+1) - range;
        if (!within_border(p) || std::ranges::find(ticking,chunk_of(p)) == ticking.end()) continue;
        const auto top = ctx.column_top(p.x,p.z);
        if (!top) continue;
        p.y = *top;
        while (p.y >= ctx.world().min_y && !motion_blocking_no_leaves(ctx.block(p))) --p.y;
        if (!ctx.world().contains_y(p.y) || !monster_floor(ctx.block(p),ctx.bundle().schema.content_release)) continue;
        ++p.y;
        if (!ctx.world().contains_y(p.y+1) || ctx.biome_at(p) == "minecraft:the_void" ||
            std::ranges::find(planned,p) != planned.end()) continue;
        const physics::Aabb room{double(p.x),double(p.y),double(p.z),p.x+1.,p.y+2.,p.z+1.};
        if (!spawn_space(ctx,room,false)) continue;
        bool occupied{};
        for (auto id : detail::entities_intersecting(ctx,room)) {
            const auto* actor = ctx.peek_entity(id);
            if (actor && blocks_monster_spawn(*actor)) { occupied = true; break; }
        }
        for (const auto& player : ctx.presences()) {
            const auto at = player.position;
            if (!player.spectator && room.intersects({at.x-.3,at.y,at.z-.3,at.x+.3,at.y+1.8,at.z+.3})) {
                occupied = true;
                break;
            }
        }
        if (!occupied) return p;
    }
    return {};
}
} // namespace

void trade_caravan(RuleContext& ctx, TraderSchedule& schedule, std::span<const ChunkPos> ticking,
                   std::uint64_t seed) {
    if (ctx.dimension() != DimensionId::overworld || !ctx.final_ids() ||
        !ctx.game_rule("doMobSpawning") || !ctx.game_rule("doTraderSpawning")) return;
    const auto threshold = schedule.chance;
    schedule.chance = static_cast<std::uint8_t>(std::clamp(25+threshold,25,75));
    LevelRandom source(static_cast<std::int64_t>((ctx.now()*0x9e3779b97f4a7c15ULL) ^ seed ^ 0x747261646572ULL));
    if (ticking.empty() || source.next_int(100) >= threshold || source.next_int(10)) return;
    std::vector<BlockPos> candidates;
    for (const auto& user : ctx.presences()) if (!user.spectator) candidates.push_back(block_of(user.position));
    if (candidates.empty()) return;
    const auto target = meeting(ctx,candidates[source.next_int(static_cast<int>(candidates.size()))]);
    const auto found = site(ctx,ticking,source,target,48,{});
    if (!found) return;
    std::vector<BlockPos> where{*found};
    for (int i = 0; i < 2; ++i)
        if (const auto pos = site(ctx,ticking,source,*found,4,where)) where.push_back(*pos);
    if (!ctx.can_spawn_linked(static_cast<unsigned>(where.size()))) return;
    for (std::size_t i = 0; i < where.size(); ++i) {
        Entity actor{i ? EntityKind::trader_llama : EntityKind::wandering_trader};
        const auto p = where[i];
        actor.position = {p.x+.5,double(p.y),p.z+.5};
        detail::prepare_hostile_mob(ctx,actor);
        auto& mob = actor.mob();
        mob.yaw = mob.head_yaw = source.next_float()*360.f;
        auto& a = mob.edit_equipped();
        if (!i) {
            auto& trader = wildlife::as<wildlife::WanderingTrader>(a.profile);
            trader.has_target = true;
            trader.target = target;
            trader.despawn = 48000;
            detail::trader::stock(ctx,actor);
        } else {
            std::get<MountData>(a.profile.data).despawn = 47999;
            if (!actor.set_leash(Leash{schedule.last})) throw std::logic_error("invalid caravan leash");
        }
        const auto id = ctx.spawn_entity(actor);
        const auto& live = *ctx.peek_entity(id);
        detail::record_spawn(ctx,id,live);
        if (i) ctx.record(TraceKind::lead_change,p,id.value);
        else schedule.last = live.uuid;
    }
    schedule.chance = 25;
}

} // namespace circuit::gameplay::spawning

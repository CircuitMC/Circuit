// SPDX-License-Identifier: AGPL-3.0-only
#include "fireball_actor.hpp"
#include "cow_breeding.hpp"

namespace circuit::gameplay::detail {

FireballActor fireball_actor(RuleContext& ctx, entity::Uuid owner, contracts::Vec3 center) {
    if (owner == entity::Uuid{}) return {};
    const contracts::PlayerKey key{owner.high, owner.low};
    if (ctx.presence_of(key)) {
        const auto* p = ctx.peek_player(key);
        if (p && p->avatar && p->avatar->dimension == ctx.dimension()) return {key};
    }
    if (const auto* shooter = ctx.find_fireball_shooter(owner)) return {{}, shooter->id};
    // A command can assign a nearby living actor that does not
    // ordinarily shoot. Keep this exceptional lookup local.
    const auto p = contracts::block_of(center);
    for (const auto id : ctx.entities_in_cells({p.x - 16, p.y - 16, p.z - 16},
                                               {p.x + 16, p.y + 16, p.z + 16})) {
        const auto* e = ctx.peek_entity(id);
        if (e && e->uuid == owner && animal::accepts_arrow(*e)) return {{}, id};
    }
    return {};
}

void record_fireball_source(RuleContext& ctx, const Entity& source, contracts::Vec3 at, bool blast) {
    const bool cloud = source.kind == EntityKind::area_effect_cloud;
    const auto uuid = cloud ? source.area_cloud().dragon_owner : source.fireball().owner;
    const auto actor = fireball_actor(ctx, uuid, source.position);
    const bool player = actor.player != contracts::PlayerKey{};
    const auto kind = cloud ? (player ? TraceKind::player_dragon_cloud_source : TraceKind::dragon_cloud_source) :
                      source.kind == EntityKind::shulker_bullet ?
                          (player ? TraceKind::player_bullet_source : TraceKind::bullet_source) :
                      source.kind == EntityKind::wither_skull ?
                          (blast ? (player ? TraceKind::player_skull_blast_source : TraceKind::skull_blast_source) :
                                   (player ? TraceKind::player_skull_source : TraceKind::skull_source)) :
                      source.kind == EntityKind::llama_spit ?
                          (player ? TraceKind::player_spit_hit : TraceKind::llama_spit_hit) :
                      source.wind_charge() ? (player ? TraceKind::player_wind_source : TraceKind::wind_source) :
                      blast ? (player ? TraceKind::player_fireball_blast_source : TraceKind::fireball_blast_source) :
                              (player ? TraceKind::player_fireball_source : TraceKind::fireball_source);
    ctx.record(kind, contracts::block_of(at), player ? actor.player.hi : actor.mob.value,
               actor.player.lo, source.id.value);
}

} // namespace circuit::gameplay::detail

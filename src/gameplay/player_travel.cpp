// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "player_travel.hpp"
#include "internal.hpp"
#include "player_internal.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/rng.hpp>
#include <algorithm>
#include <bit>
#include <numbers>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::DimensionId;
constexpr auto cooldown = PlayerPortalState::cooldown_ticks;

void contact(RuleContext& ctx, PlayerPortalState& portal, const physics::Aabb& body) {
    const auto box = body.deflate(1e-7);
    const auto low = contracts::block_of({box.min_x, box.min_y, box.min_z});
    const auto high = contracts::block_of({box.max_x, box.max_y, box.max_z});
    for (int y = low.y; y <= high.y; ++y) {
        if (!ctx.world().contains_y(y)) continue;
        for (int z = low.z; z <= high.z; ++z)
            for (int x = low.x; x <= high.x; ++x) {
                const BlockPos p{x, y, z};
                const auto cell = ctx.block(p);
                if (cell.is_air() || cell.is_unloaded()) continue;
                const bool gate = ctx.dimension() != DimensionId::the_end && is_nether_portal(cell);
                if (!gate && (ctx.dimension() == DimensionId::the_nether || cell != end_portal_block() ||
                              box.min_y >= y + 0.75 || box.max_y <= y + 0.375)) continue;
                if (portal.cooldown) portal.cooldown = cooldown;
                else if (gate) portal.nether_entry = p;
                else {
                    portal.charge = 0;
                    portal.end_entry = true;
                }
                return;
            }
    }
}

// Repeat visits return without a respawn command. Resolve that landing
// from replayable inputs without consuming either dimension's level RNG.
BlockPos return_target(RuleContext& ctx, contracts::PlayerKey key, BlockPos home) {
    const auto r = std::clamp(ctx.game_rule("spawnRadius"), 0, 64);
    if (!r) return arrival_site(home);
    Rng rng(key.hi ^ std::rotl(key.lo, 31) ^ ctx.now());
    const auto offset = [&] { return static_cast<int>(rng.bounded(2 * r + 1)) - r; };
    const BlockPos p{home.x + offset(), home.y, home.z + offset()};
    return arrival_site(p);
}

Vec3 spawn_surface(RuleContext& ctx, BlockPos p) {
    const auto top = ctx.column_top(p.x, p.z);
    if (!top) throw std::logic_error("missing player return column");
    for (int y = *top; y >= ctx.world().min_y; --y) {
        const auto cell = ctx.block({p.x, y, p.z});
        if (cell.is_air()) continue;
        const auto boxes = physics::collision_boxes(cell, ctx.bundle().schema.content_release);
        if (boxes.empty()) continue;
        return {p.x + 0.5, y + 1., p.z + 0.5};
    }
    return {p.x + 0.5, double(std::clamp(p.y, ctx.world().min_y, ctx.world().min_y + ctx.world().height - 1)), p.z + 0.5};
}
} // namespace

std::optional<PlayerTrip> player_portal_turn(RuleContext& ctx, contracts::PlayerKey key,
                                              PlayerAvatar& a, player::Pose pose, BlockPos spawn) {
    auto& portal = a.portal;
    if (portal.cooldown) --portal.cooldown;
    // Lying down clears pending travel. Sampling the standing box above
    // the pillow can recreate an entry that is invalid on a sleeping avatar.
    if (a.game_mode == 3 || a.vehicle.value || a.sleeping_at) {
        portal.charge = 0;
        portal.nether_entry.reset();
        portal.end_entry = false;
        return {};
    }
    const auto dim = ctx.dimension();
    // Containers have no separate dimension. Close them in the source
    // world while the old presence still owns its viewer count.
    const auto leave = [&] {
        auto at = a.position;
        at.y += 1.32;
        plan_close(ctx, {key, at, {}}).value()();
    };
    if (portal.end_entry) {
        leave();
        portal = {};
        if (dim == DimensionId::the_end && !a.seen_credits) {
            a.awaiting_credits = true;
            return {};
        }
        if (dim == DimensionId::the_end) {
            PlayerTrip trip{key, DimensionId::overworld, {}, pose.id(), return_target(ctx, key, spawn)};
            if (const auto& point = a.respawn) {
                if (can_load_spawn(ctx.bundle(), *point)) {
                    trip.destination = point->dimension;
                    trip.personal = point->position;
                } else {
                    a.respawn.reset();
                }
            }
            return trip;
        }
        return PlayerTrip{key, DimensionId::the_end, {}, pose.id(), {}};
    }
    if (const auto entry = portal.nether_entry) {
        const int delay = ctx.game_rule(a.game_mode == 1 ? "playersNetherPortalCreativeDelay" :
                                                        "playersNetherPortalDefaultDelay");
        if (portal.charge >= delay && !nether_closed(ctx)) {
            leave();
            portal = {};
            const auto to = dim == DimensionId::overworld ? DimensionId::the_nether : DimensionId::overworld;
            auto source = nether_opening(*entry, [&](BlockPos p) { return ctx.block(p); });
            return PlayerTrip{key, to, NetherTrip{source, PortalSearch(to, a.position, ctx.host_rules().size, arrival_border(ctx, to))}, pose.id(), {}};
        }
        if (portal.charge < delay) ++portal.charge;
        portal.nether_entry.reset();
    } else portal.charge = std::max(0, portal.charge - 4);
    contact(ctx, portal, player::body(a.position, pose.id()));
    return {};
}

void request_player_landing(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits, const PlayerTrip& trip) {
    if (trip.gate) request_gate_column(tickets, now, limits, trip.destination, trip.gate->search);
    else if (trip.personal) request_return_column(tickets, now, limits, *trip.personal, trip.destination);
    else if (trip.destination == DimensionId::the_end) request_end_platform(tickets, now, limits);
    else request_return_column(tickets, now, limits, trip.spawn);
}

bool resolve_player_return(RuleContext& ctx, PlayerTrip& trip) {
    if (!trip.personal) return true;
    auto& a = ctx.player(trip.key).avatar.value();
    auto landing = personal_spawn(ctx, a);
    if (!landing) throw std::logic_error("personal return was not loaded");
    if (*landing) {
        trip.landing = **landing;
        return true;
    }
    a.respawn.reset();
    trip.personal.reset();
    trip.destination = DimensionId::overworld;
    return false;
}

Presence land_player(RuleContext& ctx, const PlayerTrip& trip, float spawn_angle) {
    auto& inv = ctx.player(trip.key);
    auto& a = inv.avatar.value();
    if (a.dimension != trip.destination) {
        inv.profile.enter();
        if (trip.destination == DimensionId::the_nether) inv.profile.entered_nether = a.position;
        else inv.profile.entered_nether.reset();
    }
    if (trip.gate) {
        const auto& gate = *trip.gate;
        const auto to = gate_exit(ctx, gate);
        const auto shape = player::body({}, trip.pose);
        a.position = gate_position(a.position, shape.max_x - shape.min_x, shape.max_y, gate.source, to);
        if ((gate.source ? gate.source->along : contracts::Direction::east) != to.along) a.yaw += 90.f;
    } else if (trip.landing) {
        a.position = trip.landing->position;
        a.yaw = trip.landing->yaw;
        a.pitch = 0;
    } else if (trip.destination == DimensionId::the_end) {
        place_end_platform(ctx);
        a.position = {100.5, 49., 0.5};
        a.yaw = 90.f;
    } else {
        a.position = spawn_surface(ctx, trip.spawn);
        a.yaw = spawn_angle;
        a.pitch = 0;
    }
    a.on_ground = false;
    a.fall_distance = 0;
    a.clear_motion();
    a.dimension = trip.destination;
    a.portal = {};
    a.portal.cooldown = cooldown;
    if (!living::valid(a)) throw std::logic_error("invalid portal landing");
    return {trip.key, a.position, false, a.held};
}

std::optional<contracts::DimensionId> pearl_source(RuleContext& ctx, contracts::PlayerKey owner, Vec3 to, EntityId id) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !contracts::within_border(to) || std::abs(to.y) > 4096.)
        return {};
    const auto* ball = ctx.peek_entity(id);
    if (!ball || ball->kind != EntityKind::ender_pearl || ball->position != to ||
        !ball->ender_pearl().thrown || ball->ender_pearl().thrown->owner != owner)
        return {};
    const auto* inv = ctx.peek_player(owner);
    if (!inv || !inv->avatar) return {};
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.sleeping_at || a.awaiting_credits) return {};
    return a.dimension;
}

void leave_for_pearl(RuleContext& ctx, contracts::PlayerKey key) {
    boats::detach(ctx, key);
    // The container belongs to the source world. Return the cursor
    // there so a full inventory drops the overflow in the right level.
    auto drop = ctx.player(key).avatar->position;
    drop.y += 1.32;
    plan_close(ctx, {key, drop, {}}).value()();
}

namespace {
void spawn_endermite(RuleContext& ctx, EntityId pearl, const PlayerAvatar& owner) {
    if (!ctx.game_rule("doMobSpawning") || !ctx.final_ids() || !ctx.can_spawn_linked(1)) return;
    // The level is the projectile's, but the coordinates and rotation are
    // the owner's before arrival. This also holds for a return from the Nether.
    const auto pos = owner.position;
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(pos)))) return;
    // Both releases produced about one child per twenty eligible landings.
    // For replay use the shot's remaining stream. The recordings do not
    // identify the server's stream or the precise head angle distribution.
    auto random = own_random(*ctx.peek_entity(pearl));
    if (random.next_float() >= .05f) return;
    Entity child(EntityKind::endermite);
    child.position = pos;
    auto& m = child.endermite();
    m.yaw = owner.yaw;
    m.pitch = owner.pitch;
    m.head_yaw = random.next_float() * (2.f * std::numbers::pi_v<float>);
    keep_random(child, random);
    const auto id = ctx.spawn_entity(child);
    record_spawn(ctx, id, *ctx.peek_entity(id));
}
} // namespace

void arrive_by_pearl(RuleContext& ctx, contracts::PlayerKey key, Vec3 to, EntityId id) {
    boats::detach(ctx, key);
    auto& inv = ctx.player(key);
    auto& a = *inv.avatar;
    spawn_endermite(ctx, id, a);
    inv.profile.enter();
    if (a.dimension != ctx.dimension()) {
        if (ctx.dimension() == DimensionId::the_nether) inv.profile.entered_nether = a.position;
        else inv.profile.entered_nether.reset();
    }
    a.clear_motion();
    a.position = to;
    a.dimension = ctx.dimension();
    a.fall_distance = 0.;
    a.on_ground = false;
    const auto cooldown = a.portal.cooldown;
    a.portal = {};
    a.portal.cooldown = cooldown;
    ctx.record(TraceKind::pearl_arrival, contracts::block_of(to),
               contracts::double_bits(to.x), contracts::double_bits(to.y), contracts::double_bits(to.z));
    if (player::hit(ctx, inv, a, Harm::ender_pearl, 5.f).lethal) {
        player_death(ctx, key, a);
        ctx.remove_dead_player(key);
    }
}
} // namespace circuit::gameplay::detail

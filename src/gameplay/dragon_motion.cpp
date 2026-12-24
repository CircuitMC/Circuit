// SPDX-License-Identifier: AGPL-3.0-only
#include "dragon_motion.hpp"
#include "dragon_parts.hpp"
#include "hostile.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {
namespace {
constexpr double rad = std::numbers::pi / 180.;
double wrap(double a) {
    a = std::fmod(a, 360.);
    if (a >= 180.) a -= 360.;
    if (a < -180.) a += 360.;
    return a;
}

double alignment(double x, double z, double angle) {
    const double length = std::hypot(x, z);
    if (length < 1.e-9) return 0;
    return (x * table_sin(static_cast<float>(angle)) - z * table_cos(static_cast<float>(angle))) / length;
}

enum class Obstacle { transparent, immune, breakable };

Obstacle classify(RuleContext& ctx, BlockState state) {
    if (state.is_air() || state.is_unloaded()) return Obstacle::transparent;
    const auto tag = physics::registry_state_of(state);
    const auto id = tag ? registry::block_of(*tag) : std::nullopt;
    if (!id) return Obstacle::immune;
    const auto name = registry::block(*id).name;
    const auto* data = ctx.data();
    const auto tagged = [&](std::string_view key, bool baseline) {
        if (!data || data->block_tag_protocol != ctx.bundle().protocol) return baseline;
        auto found = data->block_tags.find(key);
        return found != data->block_tags.end() ? std::ranges::binary_search(found->second, *id) : baseline;
    };
    if (tagged("minecraft:dragon_transparent", name == "light" || name == "fire" || name == "soul_fire"))
        return Obstacle::transparent;
    // The two public block tags differ by the 772 test blocks.
    const bool protected_block = name == "barrier" || name == "bedrock" || name == "end_portal" ||
        name == "end_portal_frame" || name == "end_gateway" || name == "command_block" ||
        name == "repeating_command_block" || name == "chain_command_block" || name == "structure_block" ||
        name == "jigsaw" || name == "moving_piston" || name == "obsidian" || name == "crying_obsidian" ||
        name == "end_stone" || name == "iron_bars" || name == "respawn_anchor" || name == "reinforced_deepslate" ||
        (ctx.bundle().protocol == 772 && (name == "test_block" || name == "test_instance_block"));
    return tagged("minecraft:dragon_immune", protected_block) ? Obstacle::immune : Obstacle::breakable;
}

bool tunnel(RuleContext& ctx, const physics::Aabb& box, bool break_blocks) {
    const auto lo = contracts::block_of({box.min_x, box.min_y, box.min_z});
    const auto hi = contracts::block_of({box.max_x, box.max_y, box.max_z});
    bool slowed = false;
    std::optional<BlockPos> debris;
    for (int z = lo.z; z <= hi.z; ++z)
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x) {
                const BlockPos p{x,y,z};
                if (!in_world(ctx.world(), p)) continue;
                const auto block = ctx.block(p);
                const auto kind = classify(ctx, block);
                if (kind == Obstacle::transparent) continue;
                if (!break_blocks || kind == Obstacle::immune) {
                    slowed = true;
                    continue;
                }
                if (set_block(ctx, p, blocks::air())) debris = p;
            }
    if (debris) ctx.record(contracts::TraceKind::level_event, *debris, 2008);
    return slowed;
}
} // namespace

void turn_dragon(Entity& actor, Vec3 towards) {
    auto& d = actor.dragon();
    const double dx = towards.x - actor.position.x, dz = towards.z - actor.position.z;
    const double speed = 1. + std::hypot(actor.velocity.x, actor.velocity.z);
    const double wanted = dx || dz ? std::atan2(dx, -dz) / rad : d.yaw;
    const double error = std::clamp(wrap(wanted - d.yaw), -50., 50.);
    d.turn = static_cast<float>(.8 * d.turn + error / (speed * std::min(speed, 40.)));
    d.yaw = static_cast<float>(wrap(d.yaw) + .07f * d.turn);
}

void move_dragon(RuleContext& ctx, Entity& actor) {
    using contracts::block_of;
    using contracts::chunk_of;
    auto& d = actor.dragon();
    if (!d.has_waypoint) return;
    const auto from = actor.position;
    const auto [x, y, z] = d.waypoint;
    const double dx = x - from.x, dy = y - from.y, dz = z - from.z;
    const double length2 = dx*dx + dy*dy + dz*dz;
    const double flat = std::hypot(dx, dz);
    auto& v = actor.velocity;
    const double climb = d.phase == DragonPhase::land ? 1.5 : d.phase == DragonPhase::dying ? 3. : .6;
    if (flat > 0.) v.y += .01 * std::clamp(dy / flat, -climb, climb);
    else if (dy) v.y += .01 * std::copysign(climb, dy);
    const double weight = 2. / (2. + length2);
    const double dot = alignment(dx, dz, d.yaw * rad);
    const double throttle = 1. + weight * (std::clamp((4.*dot - 1.) / 3., -1., 1.) - 1.);
    turn_dragon(actor, d.waypoint);
    const float heading = static_cast<float>(d.yaw * rad);
    v.x += .06 * throttle * table_sin(heading);
    v.z -= .06 * throttle * table_cos(heading);
    const double distance = d.stalled ? .8 : 1.;
    const Vec3 next{from.x + distance*v.x, from.y + distance*v.y, from.z + distance*v.z};
    if (!contracts::within_border(next) || !ctx.chunk_generation(chunk_of(block_of(next)))) {
        d.has_waypoint = false;
        d.waypoint = {};
        v = {};
        return;
    }
    const auto drag = .875 + .075 * std::clamp(alignment(v.x, v.z, heading), -1., 1.);
    v = {v.x * drag, v.y * .91, v.z * drag};
    const auto prior = chunk_of(block_of(from)), after = chunk_of(block_of(next));
    if (prior != after) ctx.record(contracts::TraceKind::entity_changed_chunk, block_of(next), actor.id.value,
                                   contracts::pack_chunk(prior), contracts::pack_chunk(after));
    ctx.relocate_entity(actor.id, next);
}

void dragon_contact(RuleContext& ctx, Entity& actor) {
    const auto parts = dragon_parts(actor);
    auto& d = actor.dragon();
    if (!d.hurt_time && d.health > 0) {
        for (const auto& player_info : ctx.presences()) {
            if (player_info.spectator) continue;
            const auto box = player::body(player_info.position, ctx.player_pose(player_info.player));
            const bool head = parts[0].box().inflate(1,1,1).intersects(box) ||
                              parts[1].box().inflate(1,1,1).intersects(box);
            const bool wing = !d.perched() && (parts[6].box().inflate(4,2,4).move(0,-2,0).intersects(box) ||
                                               parts[7].box().inflate(4,2,4).move(0,-2,0).intersects(box));
            if (head || wing) hostile_swing(ctx, actor, player_info.player, head ? 10.f : 5.f);
        }
    }
    const bool grief = ctx.game_rule("mobGriefing") != 0;
    bool blocked = false;
    for (int i : {0, 1, 2}) blocked |= tunnel(ctx, parts[i].box(), grief);
    d.stalled = blocked;
}
} // namespace circuit::gameplay::detail

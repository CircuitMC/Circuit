// SPDX-License-Identifier: AGPL-3.0-only
#include "storm.hpp"
#include "mount.hpp"
#include "internal.hpp"
#include <circuit/gameplay/avatars.hpp>
#include "precipitation.hpp"
#include <algorithm>
#include <optional>
#include <vector>

// Java Edition thunderstorms (Minecraft Wiki, Thunderstorm and Lightning
// Rod). The two server observations include randomTickSpeed 0, a covered
// rod, a horizontal rod and natural bolts at the center of the chosen cell.
namespace circuit::gameplay::detail {
namespace {
constexpr int range = 128;

bool open(RuleContext& ctx, BlockPos pos) {
    const auto y = climate::surface(ctx, pos);
    return y && *y <= pos.y;
}

std::optional<BlockPos> conductor(RuleContext& ctx, BlockPos origin) {
    const auto low = contracts::chunk_of({origin.x - range, 0, origin.z - range});
    const auto high = contracts::chunk_of({origin.x + range, 0, origin.z + range});
    std::optional<BlockPos> nearest;
    int best = range * range;
    for (auto pos : ctx.lightning_rods(low, high)) {
        const int dx = pos.x - origin.x, dy = pos.y - origin.y, dz = pos.z - origin.z;
        if (dy < -range || dy > range) continue;
        const int distance = dx * dx + dy * dy + dz * dz;
        // An explicit tie break keeps the palette and sparse executors in
        // agreement independently of a column's load and mutation history.
        if (distance > best || (nearest && distance == best && !(pos < *nearest))) continue;
        if (!open(ctx, {pos.x, pos.y + 1, pos.z})) continue;
        nearest = pos;
        best = distance;
    }
    if (nearest) ++nearest->y;
    return nearest;
}

BlockPos strike_target(RuleContext& ctx, BlockPos at) {

    const auto& shape = ctx.world();
    const double ceiling = shape.min_y + shape.height;
    const physics::Aabb area{at.x - 3., at.y - 3., at.z - 3., at.x + 4., ceiling + 3., at.z + 4.};
    std::vector<BlockPos> bodies;
    const auto consider = [&](contracts::Vec3 feet) {
        const auto cell = contracts::block_of(feet);
        if (open(ctx, cell)) bodies.push_back(cell);
    };
    for (auto id : entities_intersecting(ctx, area)) {
        const auto* e = ctx.peek_entity(id);
        if (e && (animal_species(e->kind) || e->kind == EntityKind::endermite || e->undead_family()))
            consider(e->position);
    }
    for (const auto& p : ctx.presences()) {
        if (p.spectator || !area.intersects(player::body(p.position, ctx.player_pose(p.player)))) continue;
        const auto* state = ctx.peek_player(p.player);
        if (state && state->avatar && !state->avatar->living.dead) consider(p.position);
    }
    if (!bodies.empty()) return bodies[ctx.random_int(static_cast<int>(bodies.size()))];
    if (at.y == shape.min_y) at.y += 2;
    return at;
}

} // namespace

void try_lightning(RuleContext& ctx, ChunkPos chunk) {
    if (ctx.random_int(100000) != 0) return;
    const auto pick = ctx.random_tick_pick() >> 2;
    const BlockPos column{chunk.x * 16 + static_cast<int>(pick & 15), 0,
                          chunk.z * 16 + static_cast<int>((pick >> 8) & 15)};
    const auto height = climate::surface(ctx, column);
    if (!height) return;
    const BlockPos origin{column.x, *height, column.z};
    const auto rod = conductor(ctx, origin);
    const auto target = rod ? *rod : strike_target(ctx, origin);
    if (!open(ctx, target)) return;
    auto biome = target;
    biome.y = std::clamp(biome.y, ctx.world().min_y, ctx.world().min_y + ctx.world().height - 1);
    if (climate::form(ctx, biome, target) != climate::Form::rain) return;
    // Natural spawns have zero yaw and retain the center of the cell.
    const contracts::Vec3 feet{target.x + .5, static_cast<double>(target.y), target.z + .5};
    const bool trap = !rod && mounts::storm_trap(ctx, feet);
    spawn_lightning(ctx, feet, true, trap);
}
} // namespace circuit::gameplay::detail

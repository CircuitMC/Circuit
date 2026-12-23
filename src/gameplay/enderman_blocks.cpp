// SPDX-License-Identifier: AGPL-3.0-only
#include "enderman_attention.hpp"
#include "block_ray.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::enderman {
namespace {

bool empty(RuleContext& ctx, BlockPos cell) {
    const physics::Aabb box{double(cell.x), double(cell.y), double(cell.z),
                            cell.x + 1., cell.y + 1., cell.z + 1.};
    for (const auto& p : ctx.presences())
        if (!p.spectator && player::body(p.position, ctx.player_pose(p.player)).intersects(box)) return false;
    return entities_intersecting(ctx, box).empty();
}

std::optional<BlockState> take(RuleContext& ctx, Vec3 feet, BlockPos cell, BlockState state) {
    const auto* data = ctx.data();
    if (!data || data->block_tag_protocol != ctx.bundle().protocol) return {};
    const auto tag = data->block_tags.find("minecraft:enderman_holdable");
    if (tag == data->block_tags.end()) return {};
    const auto raw = physics::registry_state_of(state);
    if (!raw || !registry::block_entity_type(*raw).empty()) return {};
    const auto block = registry::block_of(*raw);
    if (!block || !std::ranges::binary_search(tag->second, *block)) return {};
    const auto start = contracts::block_of(feet);
    const auto intercept = first_block(ctx, {start.x + .5, cell.y + .5, start.z + .5},
                                      {cell.x + .5, cell.y + .5, cell.z + .5}, RayPurpose::item);
    if (!intercept || intercept->block != cell) return {};
    // The held block starts from its default state. A command can
    // supply explicit properties, retained until a successful placement.
    const auto plain = registry::block(*block).default_state;
    return physics::modeled_state_of(plain).value_or(BlockState::registered(plain));
}

bool place(RuleContext& ctx, BlockPos cell, BlockState held) {
    if (cell.y <= ctx.world().min_y) return false;
    const auto under = ctx.block(cell.relative(Direction::down));
    const auto floor = physics::registry_state_of(under);
    const auto block = floor ? registry::block_of(*floor) : std::nullopt;
    if (!block || registry::game_name(*block) == "bedrock" ||
        registry::collision(*floor) != registry::Collision::full) return false;
    const auto material = physics::registry_state_of(held);
    return material && registry::block_entity_type(*material).empty() && !holds_water_fluid(held) &&
           !is_lava(held) && can_survive(ctx, cell, held) && empty(ctx, cell);
}
} // namespace

void handle_block(RuleContext& ctx, EntityId id) {
    if (!ctx.game_rule("mobGriefing")) return;
    auto& actor = *ctx.entity(id);
    const auto before = actor.mob().enderman.carried;
    const bool placing = !before.is_air();
    auto random = own_random(actor);
    if (random.next_int(placing ? 2000 : 20)) {
        keep_random(actor, random);
        return;
    }
    const auto feet = actor.position;
    const auto width = placing ? 2 : 4;
    const auto x = feet.x + (random.next_double() - .5) * width;
    const auto y = feet.y + random.next_double() * (placing ? 2 : 3);
    const auto z = feet.z + (random.next_double() - .5) * width;
    keep_random(actor, random);
    const auto cell = contracts::block_of({x, y, z});
    if (!contracts::within_border(cell) || !ctx.world().contains_y(cell.y) ||
        !ctx.chunk_generation(contracts::chunk_of(cell)) || ctx.peek_block_entity(cell)) return;
    const auto world = ctx.block(cell);
    if (world.is_unloaded() || world.is_air() != placing) return;
    auto after = blocks::air();
    if (placing) {
        if (!place(ctx, cell, before)) return;
    } else {
        const auto held = take(ctx, feet, cell, world);
        if (!held || held->is_air()) return;
        after = *held;
    }
    const auto owner = actor.uuid;
    if (!set_block(ctx, cell, placing ? before : blocks::air())) return;
    ctx.entity(id)->mob().enderman.carried = after;
    ctx.record(TraceKind::enderman_carry, cell, id.value, before.raw(), after.raw());
    if (!vibration::dampens(placing ? before : world))
        vibration::offer(ctx, {placing ? vibration::Event::block_place : vibration::Event::block_destroy,
                               {cell.x + .5, cell.y + .5, cell.z + .5}, owner});
}
} // namespace circuit::gameplay::detail::enderman

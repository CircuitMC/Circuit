// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "sensor.hpp"
#include <algorithm>
#include <string>

namespace circuit::gameplay::detail {
namespace {
bool available(RuleContext& ctx) {
    return ctx.bundle().protocol == 772 && ctx.bundle().rules->id == contracts::portal_rules;
}

int hydration(BlockState s) {
    for (const auto& [key, value] : registry::properties(s.registry_state()))
        if (key == "hydration") return value.front() - '0';
    return 0;
}

float facing(BlockState s) {
    for (const auto& [key, value] : registry::properties(s.registry_state())) {
        if (key != "facing") continue;
        if (value == "north") return 180.f;
        if (value == "east") return -90.f;
        if (value == "west") return 90.f;
    }
    return 0.f;
}

void hatch(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return;
    Entity baby{EntityKind::happy_ghast};
    baby.position = {pos.x + .5, double(pos.y), pos.z + .5};
    auto& m = baby.mob();
    m.yaw = m.head_yaw = facing(s);
    m.edit_equipped().profile.age = -24000;
    set_block(ctx, pos, blocks::water_source());
    const auto id = ctx.spawn_entity(baby);
    record_spawn(ctx, id, baby);
    ctx.record(contracts::TraceKind::ghastling_spawn, pos, id.value);
    vibration::block(ctx, vibration::Event::entity_place, pos);
}
} // namespace

bool is_dried_ghast(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto block = registry::block_of(s.registry_state());
    return block && registry::game_name(*block) == "dried_ghast";
}

void dried_ghast_random_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    // A random selection only arms one update. Repeated picks keep its deadline.
    if (available(ctx) && (waterlogged(s) || hydration(s) != 0))
        schedule(ctx, TickList::block, pos, BlockType::other, 5000, 0);
}

void tick_dried_ghast(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!available(ctx)) return;
    // Read the current water and stage even if they changed after scheduling.
    const auto stage = hydration(s);
    const bool wet = waterlogged(s);
    if (wet && stage == 3) return hatch(ctx, pos, s);
    if (!wet && !stage) return;
    const auto next = stage + (wet ? 1 : -1);
    auto props = registry::properties(s.registry_state());
    for (auto& [key, value] : props)
        if (key == "hydration") value = std::to_string(next);
    const auto block = *registry::block_of(s.registry_state());
    set_block(ctx, pos, BlockState::registered(registry::state_of(block, props).value()));
    vibration::block(ctx, vibration::Event::block_change, pos);
    if (wet) ctx.record(contracts::TraceKind::ghast_hydration, pos, next);
}
} // namespace circuit::gameplay::detail

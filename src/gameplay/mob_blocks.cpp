// SPDX-License-Identifier: AGPL-3.0-only
#include "mob_blocks.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <span>
#include <array>
#include <stdexcept>
#include <string>

namespace circuit::gameplay::detail {
namespace {

std::string_view registered(BlockState state) {
    if (!state.is(BlockType::other)) return {};
    const auto block = registry::block_of(state.registry_state());
    return block ? registry::game_name(*block) : std::string_view{};
}

// All seven observed pairs have the same property schema, including
// deepslate's axis. Look up the actual state instead of assuming offsets.
std::optional<BlockState> paired(RuleContext& ctx, BlockState state, bool infest) {
    const auto source = physics::registry_state_of(state);
    if (!source) return {};
    const auto index = registry::block_of(*source);
    if (!index) return {};
    auto host = registry::game_name(*index);
    constexpr std::string_view prefix = "infested_";
    if (!infest) {
        if (!host.starts_with(prefix)) return {};
        host.remove_prefix(prefix.size());
    }
    constexpr std::array<std::string_view, 7> names{
        "stone", "cobblestone", "stone_bricks", "mossy_stone_bricks", "cracked_stone_bricks",
        "chiseled_stone_bricks", "deepslate"};
    if (!std::ranges::contains(names, host)) return {};
    const auto target = registry::find_block(ctx.bundle().schema.content_release,
                                            infest ? std::string(prefix).append(host) : std::string(host));
    if (!target) return {};
    const auto id = registry::state_of(*target, registry::properties(*source));
    if (!id) return {};
    return physics::modeled_state_of(*id).value_or(BlockState::registered(*id));
}

bool loaded(RuleContext& ctx, BlockPos pos) {
    return contracts::within_border(pos) && ctx.world().contains_y(pos.y) &&
           ctx.chunk_generation(contracts::chunk_of(pos));
}

EntityId birth(RuleContext& ctx, EntityKind kind, BlockPos cell, bool along_x = false) {
    Entity actor{kind};
    const bool built = kind == EntityKind::iron_golem;
    const auto dy = kind == EntityKind::wither ? .55 : built || kind == EntityKind::snow_golem ? .05 : 0.;
    actor.position = {cell.x + .5, cell.y + dy, cell.z + .5};
    if (kind == EntityKind::wither) {
        auto& m = actor.mob();
        m.health = 100.f;
        m.yaw = m.head_yaw = along_x ? 90.f : 0.f;
        std::get<contracts::WitherData>(m.edit_equipped().profile.data).invulnerable = 220;
    }
    actor.mob().player_created = built;
    const auto id = ctx.spawn_entity(actor);
    record_spawn(ctx, id, *ctx.peek_entity(id));
    return id;
}

void wake(RuleContext& ctx, BlockPos origin, LevelRandom& random) {
    const bool break_host = ctx.game_rule("mobGriefing");
    const bool release = break_host && ctx.game_rule("doTileDrops");
    // Visit each axis from the centre out. Only a matching host consumes
    // the stop draw. The vertical reach is half the horizontal reach.
    const auto next = [](int n) { return n > 0 ? -n : 1 - n; };
    for (int y = 0; y <= 5; y = next(y)) {
        if (!ctx.world().contains_y(origin.y + y)) continue;
        for (int x = 0; x <= 10; x = next(x)) {
            for (int z = 0; z <= 10; z = next(z)) {
                const BlockPos pos{origin.x + x, origin.y + y, origin.z + z};
                if (!contracts::within_border(pos)) continue;
                const auto state = ctx.block(pos);
                if (!state.is(BlockType::other)) continue;
                const auto host = paired(ctx, state, false);
                if (!host) continue;
                if (break_host) {
                    if (release && (!ctx.final_ids() || !ctx.can_spawn_linked(1))) return;
                    ctx.record(TraceKind::level_event, pos, 2001, state.raw());
                    destroy_block(ctx, pos, false);
                } else {
                    set_block(ctx, pos, *host);
                }
                if (!random.next_int(2)) return;
            }
        }
    }
}

bool skull_name(std::string_view name) {
    return name == "wither_skeleton_skull" || name == "wither_skeleton_wall_skull";
}

bool soul(std::string_view name) { return name == "soul_sand" || name == "soul_soil"; }

struct Assembly {
    EntityKind kind{};
    BlockPos base{};
    bool along_x{};
    std::array<std::pair<BlockPos, BlockState>, 9> pieces{};
    std::size_t count{};
};

// A dispenser checks the supporting T before placing even the first
// skull. Only the second pass requires all three heads. A side head
// is a legal final input, so the middle of the pattern can be offset.
std::optional<Assembly> match(RuleContext& ctx, BlockPos head, bool skull, bool support_only) {
    if (skull && !ctx.difficulty()) return {};
    if (!loaded(ctx, head)) return {};
    // The long axis can point along any face. A vertical crossbar
    // works on a sideways pedestal and is consumed from top to bottom.
    for (const auto up : {Direction::up, Direction::down, Direction::north,
                          Direction::south, Direction::west, Direction::east}) {
        const auto middle = head.relative(up, -1);
        if (!loaded(ctx, middle)) continue;
        const auto material = registered(ctx.block(middle));
        const auto foot = head.relative(up, -2);
        if (!skull && material == "snow_block" && loaded(ctx, foot) && registered(ctx.block(foot)) == "snow_block") {
            Assembly line{EntityKind::snow_golem, foot};
            for (int i = 0; i < 3; ++i) {
                const auto cell = head.relative(up, -i);
                line.pieces[line.count++] = {cell, ctx.block(cell)};
            }
            return line;
        }
        if (skull ? !soul(material) : material != "iron_block") continue;
        for (auto axis : {Direction::east, Direction::south, Direction::up}) {
            if (axis == up || axis == contracts::opposite(up)) continue;
            const int offset = skull ? 1 : 0;
            for (int dx = -offset; dx <= offset; ++dx) {
                Assembly plan{skull ? EntityKind::wither : EntityKind::iron_golem, foot.relative(axis, dx),
                              axis == Direction::east || up == Direction::west || up == Direction::east};
                for (int i = 0; i != 9; ++i) {
                    const int column = 1 - i / 3, row = i % 3;
                    const auto cell = plan.base.relative(axis, column).relative(up, 2 - row);
                    if (!loaded(ctx, cell)) break;
                    const auto old = ctx.block(cell);
                    const auto name = registered(old);
                    if (row == 0) {
                        if (skull ? !support_only && !skull_name(name) : column != 0 && !old.is_air()) break;
                    } else if (row == 2 && column != 0) {
                        if (!old.is_air()) break;
                    } else if (skull ? !soul(name) : name != "iron_block") break;
                    plan.pieces[plan.count++] = {cell, old};
                }
                if (plan.count == 9) return plan;
            }
        }
    }
    return {};
}

bool complete(RuleContext& ctx, BlockPos head, bool skull, contracts::PlayerKey builder) {
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return false;
    const auto plan = match(ctx, head, skull, false);
    if (!plan) return false;
    // Clear the complete pattern before neighbours can react to the
    // removal of one arm. Retain the air corners in the ordered cues.
    const auto parts = std::span{plan->pieces}.first(plan->count);
    for (const auto& [pos, old] : parts) {
        if (old == blocks::air()) continue;
        if (ctx.peek_block_entity(pos)) ctx.remove_block_entity(pos);
        ctx.write_block(pos, blocks::air());
        ctx.record(TraceKind::block_changed, pos, old.raw(), blocks::air().raw());
    }
    for (const auto& [pos, old] : parts)
        ctx.record(TraceKind::level_event, pos, 2001, old.raw(), plan->count == 3 ? 3 : 2);
    const auto id = birth(ctx, plan->kind, plan->base, plan->along_x);
    const auto cue = skull ? TraceKind::wither_built : plan->count == 3 ?
        TraceKind::snow_golem_built : TraceKind::iron_golem_built;
    ctx.record(cue, plan->base, id.value, builder.hi, builder.lo);
    for (const auto& [pos, old] : parts) {
        notify_neighbors(ctx, pos, std::nullopt, old);
        if (old != blocks::air()) shape_updates(ctx, pos, old, blocks::air());
    }
    return true;
}

} // namespace

bool assemble_golem(RuleContext& ctx, BlockPos head, BlockState state, contracts::PlayerKey builder) {
    const auto name = registered(state);
    const bool skull = skull_name(name);
    if (skull ? builder == contracts::PlayerKey{} : name != "carved_pumpkin" && name != "jack_o_lantern") return false;
    return ctx.block(head) == state && complete(ctx, head, skull, builder);
}

bool dispense_head(RuleContext& ctx, BlockPos head, Direction facing, bool skull) {
    if (!ctx.block(head).is_air() || !match(ctx, head, skull, true)) return false;
    const auto key = registry::find_block(ctx.bundle().schema.content_release,
                                          skull ? "wither_skeleton_skull" : "carved_pumpkin");
    if (!key) return false;
    auto state = registry::block(*key).default_state;
    if (skull) {
        auto properties = registry::properties(state);
        for (auto& [k, v] : properties)
            if (k == "rotation") v = facing == Direction::south ? "8" : facing == Direction::west ? "12" :
                                     facing == Direction::east ? "4" : "0";
        const auto rotated = registry::state_of(*key, properties);
        if (!rotated) return false;
        state = *rotated;
    }
    if (!set_block(ctx, head, BlockState::registered(state))) return false;
    if (skull && ctx.block(head) == BlockState::registered(state)) complete(ctx, head, true, {});
    return true;
}

bool release_silverfish(RuleContext& ctx, BlockPos pos, BlockState state, const contracts::ItemStack& tool, bool exploded) {
    if (!registered(state).starts_with("infested_") || !paired(ctx, state, false)) return false;
    if (!ctx.game_rule("doTileDrops")) return true;
    const auto* data = ctx.data();
    if (!exploded && !tool.empty() && data && data->enchantment_level &&
        std::ranges::any_of(data->keeps_infested, [&](auto id) { return data->enchantment_level(tool, id) > 0; }))
        return false; // The host item comes from its loot table.
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) throw std::overflow_error("silverfish identity exhausted");
    const auto id = birth(ctx, EntityKind::silverfish, pos);
    ctx.record(TraceKind::silverfish_smoke, pos, id.value);
    return true;
}

bool silverfish_blocks(RuleContext& ctx, EntityId id, Entity& actor) {
    if (!actor.mob().health || actor.mob().no_ai) return false;
    const auto cell = contracts::block_of(actor.position);
    const bool call = actor.mob().wake_ticks && !--actor.mob().wake_ticks;
    const bool waiting = actor.mob().wake_ticks || actor.mob().activity.target != contracts::PlayerKey{} ||
                         actor.mob().victim != entity::Uuid{} || actor.ground_roam().has_value();
    if (!call && (waiting || !ctx.game_rule("mobGriefing"))) return false;
    auto random = own_random(actor);
    if (call) {
        wake(ctx, cell, random);
        keep_random(*ctx.entity(id), random);
        return false;
    }
    if (!random.next_int(10)) {
        const auto where = contracts::block_of({actor.position.x, actor.position.y + .5, actor.position.z});
        const auto pos = where.relative(contracts::all_directions[random.next_int(6)]);
        if (loaded(ctx, pos)) {
            if (const auto infested = paired(ctx, ctx.block(pos), true)) {
                set_block(ctx, pos, *infested);
                ctx.record(TraceKind::silverfish_smoke, cell, id.value, 1);
                ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(RemovalReason::despawned));
                ctx.remove_entity(id);
                return true;
            }
        }
    }
    keep_random(actor, random);
    return false;
}

} // namespace circuit::gameplay::detail

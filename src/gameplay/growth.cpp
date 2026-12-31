// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <algorithm>

namespace circuit::gameplay::detail::growth {

std::string_view name_of(BlockState s) {
    const auto state = physics::registry_state_of(s);
    const auto block = state ? registry::block_of(*state) : std::nullopt;
    return block ? registry::game_name(*block) : std::string_view{};
}

std::string value_of(BlockState s, std::string_view key) {
    const auto state = physics::registry_state_of(s);
    if (!state) return {};
    for (const auto& [k, v] : registry::properties(*state))
        if (k == key) return v;
    return {};
}

BlockState with(BlockState s, std::string_view key, std::string_view value) {
    auto props = registry::properties(s.registry_state());
    for (auto& [k, v] : props)
        if (k == key) v = value;
    return BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()), props).value());
}

BlockState named(RuleContext& ctx, std::string_view name) {
    const auto block = registry::find_block(ctx.bundle().schema.content_release, name);
    return BlockState::registered(registry::block(*block).default_state);
}

BlockState named(RuleContext& ctx, std::string_view name, const std::vector<registry::Property>& props) {
    const auto block = registry::find_block(ctx.bundle().schema.content_release, name);
    return BlockState::registered(registry::state_of(*block, props).value());
}

bool water_source(BlockState s) { return s.is(BlockType::water) && s.level() == 0 && !s.flag(); }

std::string_view key_of(Direction d) {
    switch (d) {
    case Direction::down: return "down";
    case Direction::up: return "up";
    case Direction::north: return "north";
    case Direction::south: return "south";
    case Direction::west: return "west";
    case Direction::east: return "east";
    }
    return {};
}

BlockState at(RuleContext& ctx, BlockPos pos) { return ctx.world().contains_y(pos.y) ? ctx.block(pos) : blocks::air(); }

bool holds_side(RuleContext& ctx, BlockPos pos, Direction side) {
    const auto s = at(ctx, pos);
    const auto face = contracts::opposite(side);
    // Honey fills less than its cell (vine_hosts).
    if (s.is(BlockType::honey_block)) return false;
    if (face_sturdy(s, face)) return true;
    // Lichen that lies on nothing, as only a command puts it down, counts as
    // a whole block (vine_hosts).
    const auto n = name_of(s);
    if ((n == "glow_lichen" || n == "resin_clump" || n == "sculk_vein") &&
        std::ranges::none_of(contracts::all_directions, [&](Direction d) { return value_of(s, key_of(d)) == "true"; })) return true;
    const auto state = physics::registry_state_of(s);
    return state && registry::face_covered(*state, face);
}

namespace {
bool chorus(std::string_view n) { return n == "chorus_plant" || n == "chorus_flower"; }
} // namespace

bool random_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto n = name_of(s);
    if (n == "chorus_flower") chorus_random_tick(ctx, pos, s);
    else if (n == "vine") vine_random_tick(ctx, pos, s);
    else if (sapling(s)) sapling_random_tick(ctx, pos, s);
    else return false;
    return true;
}

bool shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d) {
    const auto n = name_of(s);
    if (chorus(n)) chorus_shape_update(ctx, pos, s, d);
    else if (n == "vine") vine_shape_update(ctx, pos, s, d);
    else if (living_coral(s)) living_coral_shape_update(ctx, pos, s, d);
    else if (dead_coral_plant(s)) {
        if (d == Direction::down && !face_sturdy(ctx, at(ctx, pos.relative(d)), Direction::up)) destroy_block(ctx, pos);
    }
    else if (attached(s)) attached_shape_update(ctx, pos, s, d);
    else if (n == "pale_moss_carpet") carpet_shape_update(ctx, pos, s);
    // A path under a solid block becomes dirt a tick later, as farmland does.
    else if (n == "dirt_path") farmland_shape_update(ctx, pos, d);
    // A mushroom block closes its face toward another of its kind (placement scenes).
    else if (n == "brown_mushroom_block" || n == "red_mushroom_block" || n == "mushroom_stem") {
        if (name_of(at(ctx, pos.relative(d))) == n) set_block_quiet(ctx, pos, with(s, key_of(d), "false"));
    }
    else return false;
    return true;
}

bool too_dark(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!live(ctx)) return false;
    const auto n = name_of(s);
    const bool crop = s.is(BlockType::wheat) || n == "carrots" || n == "potatoes" || n == "beetroots" || n == "torchflower_crop"
                   || (n == "pitcher_crop" && value_of(s, "half") == "lower");
    // A column has no light in the tick that loads it.
    return crop && ctx.spawn_light_ready(contracts::chunk_of(pos)) && ctx.light(pos) < 8;
}

bool ticks(BlockState s) { return living_coral(s) || bamboo_stalk(s) || (s.is(BlockType::other) && (chorus(name_of(s)) || name_of(s) == "dirt_path")); }

void block_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (living_coral(s)) living_coral_tick(ctx, pos, s);
    else if (name_of(s) == "dirt_path") tick_farmland(ctx, pos);
    else if (bamboo_stalk(s) ? !supported_at(ctx, pos, s) : !chorus_supported(ctx, pos, s)) destroy_block(ctx, pos);
}

void placed(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (living_coral(s)) living_coral_placed(ctx, pos, s);
}

} // namespace circuit::gameplay::detail::growth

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
    else return false;
    return true;
}

bool checks_support(BlockState s) { return s.is(BlockType::other) && chorus(name_of(s)); }

void support_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!chorus_supported(ctx, pos, s)) destroy_block(ctx, pos);
}

} // namespace circuit::gameplay::detail::growth

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Growth, support and movement of the blocks that only the newest rule set
// runs: chorus plants (chorus.cpp), vines (vine_spread.cpp), saplings and
// mangrove propagules (saplings.cpp), the dragon egg (dragon_egg.cpp) and bone
// meal on them and on small plants (bone_meal_plants.cpp). Each function
// answers whether the block is one of these, so that the shared dispatch asks
// once and goes on otherwise.
#include "internal.hpp"
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay::detail::growth {

inline bool live(const RuleContext& ctx) { return ctx.bundle().rules->id == contracts::portal_rules; }

// A block's registry name (empty for one without a registry state), a
// property's value (empty without it), the state with one property changed,
// and a named block's state: its default one, or the one `props` name.
std::string_view name_of(BlockState s);
std::string value_of(BlockState s, std::string_view key);
BlockState with(BlockState s, std::string_view key, std::string_view value);
BlockState named(RuleContext& ctx, std::string_view name);
BlockState named(RuleContext& ctx, std::string_view name, const std::vector<registry::Property>& props);
bool water_source(BlockState s);

// A random tick.
bool random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// A shape update from the neighbor on side `d`.
bool shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// Whether the block looks at its support in a block tick, and that tick.
bool checks_support(BlockState s);
void support_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// Bone meal: whether it acted; nullopt for a block of another file.
std::optional<bool> bone_meal(RuleContext& ctx, BlockPos pos, BlockState s);

// ---- chorus.cpp ----
bool chorus_supported(RuleContext& ctx, BlockPos pos, BlockState s);
void chorus_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
void chorus_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// ---- vine_spread.cpp ----
void vine_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
void vine_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// ---- saplings.cpp ----
bool sapling(BlockState s);
void sapling_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
bool sapling_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s);
// ---- dragon_egg.cpp ----
bool dragon_egg(BlockState s);
// A player's use of it, or their attack outside creative mode: it leaves for
// a free cell near it.
void teleport_egg(RuleContext& ctx, BlockPos pos, BlockState s);

} // namespace circuit::gameplay::detail::growth

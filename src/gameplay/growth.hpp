// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Growth, support and movement of the blocks that only the newest rule set
// runs: chorus plants (chorus.cpp), vines (vine_spread.cpp), saplings and
// mangrove propagules (saplings.cpp), coral blocks (coral_blocks.cpp), carpet
// walls (pale_carpet.cpp), the dragon egg (dragon_egg.cpp) and bone meal on
// them and on small plants (bone_meal_plants.cpp). Each function answers
// whether the block is one of these, so that the shared dispatch asks once
// and goes on otherwise.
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
// The property that names a side; the block at a position, air outside the
// world; and whether the block at `pos` holds what lies against it, `side`
// being the way from that to `pos` (vines, lichen, moss carpet walls): its face is
// sturdy or its shape covers it, as leaves' does.
std::string_view key_of(Direction d);
BlockState at(RuleContext& ctx, BlockPos pos);
bool holds_side(RuleContext& ctx, BlockPos pos, Direction side);

// A random tick.
bool random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// A shape update from the neighbor on side `d`.
bool shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// Whether the block has block ticks of its own here (chorus looking at its
// support, coral dying), and such a tick.
bool ticks(BlockState s);
void block_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// A state set in the world, whether put down or changed.
void placed(RuleContext& ctx, BlockPos pos, BlockState s);
// Bone meal: whether it acted; nullopt for a block of another file.
std::optional<bool> bone_meal(RuleContext& ctx, BlockPos pos, BlockState s);

// ---- chorus.cpp ----
bool chorus_supported(RuleContext& ctx, BlockPos pos, BlockState s);
// A plant joined to what is around `pos`.
BlockState chorus_plant_at(RuleContext& ctx, BlockPos pos);
void chorus_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
void chorus_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// ---- vine_spread.cpp ----
// Whether a vine at `pos` holds on `side`.
bool vine_holds(RuleContext& ctx, BlockPos pos, Direction side);
void vine_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
void vine_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// ---- saplings.cpp ----
bool sapling(BlockState s);
void sapling_random_tick(RuleContext& ctx, BlockPos pos, BlockState s);
bool sapling_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s);
// The concrete that powder becomes at `pos` with water beside or above it
// (falling.cpp); nothing for other blocks or without water.
std::optional<BlockState> wet_concrete(RuleContext& ctx, BlockPos pos, BlockState s);
// Whether a crop breaks at an update because its light is below 8; stems stay
// (crops_dark). Always false under the older rules.
bool too_dark(RuleContext& ctx, BlockPos pos, BlockState s);
// ---- pale_carpet.cpp ----
void carpet_shape_update(RuleContext& ctx, BlockPos pos, BlockState s);
// ---- trees.cpp ----
// Makes the configured feature `id` (without its namespace) at `pos` from the
// level's random and puts its blocks in the world; false when it finds no
// room, reaches a column that is not loaded, or the world has no generator.
bool grow_feature(RuleContext& ctx, std::string_view id, BlockPos pos, bool tree = false);
void grow_tree(RuleContext& ctx, BlockPos pos, BlockState s);
bool fungus(BlockState s);
std::optional<bool> fungus_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s);
bool azalea_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s);
// ---- attached.cpp ----
// Whether the block holds on another by the rules there; whether `s` (leaf
// litter, a cactus flower, a pitcher plant or crop) stays over `below`.
bool attached(BlockState s);
// Sea grass and kelp, which leave water when they go; a stalk of bamboo, which
// looks at its ground in a block tick.
bool sea_plant(BlockState s);
bool tall_sea_grass(BlockState s);
// What the bubble columns an item or falling block met on its move do to its vertical speed
// (item_bubbles.cpp).
void ride_bubbles(RuleContext& ctx, Vec3 from, Vec3 to, double size, double& rise);
// Whether sea grass can stand on `below`.
bool sea_ground(BlockState below);
// ---- ground_meal.cpp ----
// Bone meal on grass, moss and nylium; nothing for another block.
std::optional<bool> ground_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s);
// Bone meal in the water at `pos`, beside a sturdy face.
bool water_bone_meal(RuleContext& ctx, BlockPos pos);
bool bamboo_stalk(BlockState s);
bool stands_on(BlockState s, BlockState below, std::string_view release);
// Whether a cluster, lichen, candle or pointed dripstone has what it holds on.
bool holds(RuleContext& ctx, BlockPos pos, BlockState s);
void attached_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
// Support loss of attached plants and carpets. Resin uses the same drops
// but handles its own removal when the last face goes.
void lose_support(RuleContext& ctx, BlockPos pos);
void drop_unsupported(RuleContext& ctx, BlockPos pos, BlockState s);
// ---- coral_blocks.cpp ----
bool dead_coral_plant(BlockState s);
bool living_coral(BlockState s);
void living_coral_placed(RuleContext& ctx, BlockPos pos, BlockState s);
void living_coral_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d);
void living_coral_tick(RuleContext& ctx, BlockPos pos, BlockState s);
// ---- dragon_egg.cpp ----
bool dragon_egg(BlockState s);
// A player's use of it, or their attack outside creative mode: it leaves for
// a free cell near it.
void teleport_egg(RuleContext& ctx, BlockPos pos, BlockState s);

} // namespace circuit::gameplay::detail::growth

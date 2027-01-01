// SPDX-License-Identifier: AGPL-3.0-only
#include "cake.hpp"
#include "growth.hpp"
#include <algorithm>
#include <array>

// Blocks that hold on others and that the shared support table does not know
// (support.cpp), as both official servers run them (attached_support,
// attached_grounds, vine_hosts, crops_dark; the grounds of leaf litter,
// cactus flowers and pitcher crops from the plant report):
// - amethyst clusters and buds, cocoa and glow lichen look only when the block
//   they hold on changes: clusters need its sturdy face, cocoa jungle logs or
//   wood, and lichen loses the side that nothing holds, going with the last;
// - sea grass (on a sturdy top but magma's), leaf litter (on a sturdy top),
//   cactus flowers (on a top that holds a torch, farmland or a cactus),
//   pitcher plants (on soil) and pitcher crops (on farmland, with light 8 or
//   more) look at every update;
// - a half of tall sea grass, a pitcher plant or a tall pitcher crop goes when
//   the block on its other half's side is not that;
// - a stalk of bamboo looks a tick after any update, as sugar cane does, and a
//   bamboo sapling at once (bamboo_support).
namespace circuit::gameplay::detail::growth {
namespace {
constexpr std::array<std::string_view, 4> cocoa_logs{"jungle_log", "jungle_wood", "stripped_jungle_log", "stripped_jungle_wood"};

bool amethyst(std::string_view n) { return n == "amethyst_cluster" || n.ends_with("_amethyst_bud"); }
bool halved(BlockState s) { return name_of(s) != "pitcher_crop" || std::stoi(value_of(s, "age")) >= 3; }
bool two_part(std::string_view n) { return n == "tall_seagrass" || n == "pitcher_plant" || n == "pitcher_crop"; }

Direction facing(BlockState s) {
    const auto f = value_of(s, "facing");
    for (const auto d : contracts::all_directions)
        if (key_of(d) == f) return d;
    return Direction::up;
}

bool other_half(BlockState s, BlockState other, std::string_view half) {
    return name_of(other) == name_of(s) && value_of(other, "half") == half;
}

// Whether what looks at every update stays over `below`.
bool stays(RuleContext& ctx, BlockPos pos, BlockState s, BlockState below) {
    const auto n = name_of(s);
    if (sea_plant(s)) return sea_ground(below);
    if (n == "pitcher_crop" && too_dark(ctx, pos, s)) return false;
    return stands_on(s, below, ctx.bundle().schema.content_release);
}
} // namespace

bool stands_on(BlockState s, BlockState below, std::string_view release) {
    const auto n = name_of(s), under = name_of(below);
    const auto state = physics::registry_state_of(below);
    if (!state) return false;
    if (n == "leaf_litter") return registry::sturdy_face(*state, Direction::up, release);
    if (n == "cactus_flower") return under == "farmland" || under == "cactus" || registry::supports_middle(*state, Direction::up, release);
    if (n == "pitcher_crop") return under == "farmland";
    return n == "pitcher_plant" && registry::soil(*state);
}

bool sea_ground(BlockState below) {
    const auto state = physics::registry_state_of(below);
    return name_of(below) != "magma_block" && !is_leaves(below) && state
        && (face_sturdy(below, Direction::up) || registry::face_covered(*state, Direction::up));
}

bool sea_plant(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto n = name_of(s);
    return n == "seagrass" || n == "tall_seagrass" || n == "kelp" || n == "kelp_plant";
}

bool tall_sea_grass(BlockState s) { return s.is(BlockType::other) && name_of(s) == "tall_seagrass"; }

bool bamboo_stalk(BlockState s) { return s.is(BlockType::other) && name_of(s) == "bamboo"; }

bool attached(BlockState s) {
    const auto n = name_of(s);
    return amethyst(n) || two_part(n) || n == "cocoa" || n == "glow_lichen" || n == "seagrass" || n == "leaf_litter"
        || n == "cactus_flower";
}

bool holds(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto n = name_of(s);
    if (amethyst(n)) return face_sturdy(at(ctx, pos.relative(contracts::opposite(facing(s)))), facing(s));
    if (n == "glow_lichen")
        return std::ranges::any_of(contracts::all_directions, [&](Direction d) {
            return value_of(s, key_of(d)) == "true" && holds_side(ctx, pos.relative(d), d);
        });
    if (n == "candle" || n.ends_with("_candle")) return cake::supported(ctx, pos, s);
    return !is_pointed_dripstone(s) || dripstone_supported(ctx, pos, s);
}

void attached_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d) {
    const auto n = name_of(s);
    const auto beside = at(ctx, pos.relative(d));
    if (amethyst(n)) {
        if (d == contracts::opposite(facing(s)) && !face_sturdy(beside, facing(s))) destroy_block(ctx, pos);
        return;
    }
    if (n == "cocoa") {
        if (d == facing(s) && std::ranges::find(cocoa_logs, name_of(beside)) == cocoa_logs.end()) destroy_block(ctx, pos);
        return;
    }
    if (n == "glow_lichen") {
        // One on no face at all, as only a command puts it down, goes with any
        // update (placement scenes).
        if (std::ranges::none_of(contracts::all_directions, [&](Direction o) { return value_of(s, key_of(o)) == "true"; })) {
            destroy_block(ctx, pos);
            return;
        }
        if (value_of(s, key_of(d)) != "true" || holds_side(ctx, pos.relative(d), d)) return;
        const auto left = with(s, key_of(d), "false");
        if (std::ranges::any_of(contracts::all_directions, [&](Direction o) { return value_of(left, key_of(o)) == "true"; })) set_block_quiet(ctx, pos, left);
        else destroy_block(ctx, pos);
        return;
    }
    const auto below = at(ctx, pos.relative(Direction::down));
    if (two_part(n) && halved(s)) {
        const bool upper = value_of(s, "half") == "upper";
        if (upper ? !other_half(s, below, "lower")
                  : (d == Direction::up && !other_half(s, beside, "upper")) || !stays(ctx, pos, s, below)) destroy_block(ctx, pos);
        return;
    }
    if (!stays(ctx, pos, s, below)) lose_support(ctx, pos);
}

} // namespace circuit::gameplay::detail::growth

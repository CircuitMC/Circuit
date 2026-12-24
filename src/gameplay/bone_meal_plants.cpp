// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>

// Bone meal on the plants the older rules leave alone (meal_small and
// lichen_spread, recorded on the official 1.21.8 server with a player's
// clicks; minecraft.wiki "Bone Meal"):
// These changes send shape updates; the nylium, the hanging roots, the new tip
// of hanging moss and the wall over a carpet send neighbor updates too, the
// others none (meal_updates, meal_updates_new: pistons beside each).
// - short grass and ferns grow to their tall kind with air above them;
// - sunflowers, lilacs, rose bushes and peonies drop one of themselves at the
//   half used;
// - rooted dirt grows hanging roots and mangrove leaves a hanging propagule of
//   age 0 in air below them; a hanging propagule under age 4 ages a step;
// - pale hanging moss grows a block at its tip, into air;
// - glow lichen spreads: its faces in a shuffled order, for each a shuffled
//   order of directions, and the first place that can take a face does;
// - netherrack with a nylium in the 26 cells around it, under a block without
//   light dampening, becomes that nylium; with both kinds around, a boolean
//   draws it, false crimson and true warped (meal_refused; blocks that dampen
//   light in part were not recorded above it);
// - a pale moss carpet with air above grows a wall over each side it covers
//   that has a face to hold it above too, without a draw; the sides below them
//   turn tall (meal_carpet);
// - a sea pickle in water on a live coral block visits the 13 columns within two
//   steps, by x then z, one below its height and then at it, with a nextInt(6)
//   in each, on 0 of which a water source on live coral takes 1 + nextInt(4)
//   pickles; then the pickle used becomes four (pickle_spread, pickles_steps);
// - short dry grass grows tall; tall dry grass, bushes and firefly bushes with
//   a free side (air over ground that bears them) shuffle north, east, south
//   and west, and the first free one takes short dry grass or a bush
//   (meal_small_new, meal_bushes);
// - sea grass under two blocks of water grows tall (meal_bushes).
// Whether new pickles, bushes and sea grass send neighbor updates was not
// recorded; here pickles and bushes do and sea grass does not.
namespace circuit::gameplay::detail::growth {
namespace {
constexpr std::array<Direction, 6> directions{Direction::down, Direction::up, Direction::north, Direction::south, Direction::west, Direction::east};

bool free(RuleContext& ctx, BlockPos pos) { return ctx.world().contains_y(pos.y) && ctx.block(pos).is_air(); }

template <std::size_t N>
std::array<Direction, N> shuffled(RuleContext& ctx, std::array<Direction, N> out) {
    for (std::size_t left = out.size(); left > 1; --left)
        std::swap(out[left - 1], out[static_cast<std::size_t>(ctx.random_int(static_cast<std::int32_t>(left)))]);
    return out;
}

// ---- glow lichen ----
bool lichen(BlockState s) { return s.is(BlockType::other) && name_of(s) == "glow_lichen"; }
bool lies(BlockState s, Direction d) { return value_of(s, key_of(d)) == "true"; }

bool takes_face(RuleContext& ctx, BlockPos pos, Direction d) {
    if (!ctx.world().contains_y(pos.y)) return false;
    const auto s = ctx.block(pos);
    if (!s.is_air() && !water_source(s) && !lichen(s)) return false;
    if (lichen(s) && lies(s, d)) return false;
    return holds_side(ctx, pos.relative(d), d);
}

struct Spot {
    BlockPos pos;
    Direction face;
};
// Where the face `from` of a lichen spreads toward `d`: to that side of its
// own cell, over the same surface to the next cell, or around the edge.
std::optional<Spot> spot(RuleContext& ctx, BlockPos pos, BlockState s, Direction from, Direction d) {
    if (d == from || d == contracts::opposite(from) || lies(s, d)) return std::nullopt;
    for (const auto& [to, face] : {Spot{pos, d}, Spot{pos.relative(d), from}, Spot{pos.relative(d).relative(from), contracts::opposite(d)}})
        if (takes_face(ctx, to, face)) return Spot{to, face};
    return std::nullopt;
}

bool spread_lichen(RuleContext& ctx, BlockPos pos, BlockState s) {
    const bool any = std::ranges::any_of(directions, [&](Direction from) {
        return lies(s, from) && std::ranges::any_of(directions, [&](Direction d) { return spot(ctx, pos, s, from, d).has_value(); });
    });
    if (!any) return false;
    for (const auto from : shuffled(ctx, directions)) {
        if (!lies(s, from)) continue;
        for (const auto d : shuffled(ctx, directions)) {
            const auto to = spot(ctx, pos, s, from, d);
            if (!to) continue;
            const auto there = ctx.block(to->pos);
            auto next = lichen(there) ? there : named(ctx, "glow_lichen");
            if (!lichen(there)) {
                for (const auto face : directions) next = with(next, key_of(face), "false");
                next = with(next, "waterlogged", water_source(there) ? "true" : "false");
            }
            set_block_quiet(ctx, to->pos, with(next, key_of(to->face), "true"));
            return true;
        }
    }
    return true;
}
// The sides below the new wall turn tall in their shape update (pale_carpet.cpp).
bool grow_carpet(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto up = pos.relative(Direction::up);
    if (value_of(s, "bottom") != "true" || !free(ctx, up)) return false;
    auto above = with(named(ctx, "pale_moss_carpet"), "bottom", "false");
    bool any = false;
    for (const auto d : {Direction::north, Direction::south, Direction::west, Direction::east}) {
        if (value_of(s, key_of(d)) == "none" || !holds_side(ctx, up.relative(d), d)) continue;
        above = with(above, key_of(d), "low");
        any = true;
    }
    if (any) set_block(ctx, up, above);
    return any;
}

bool grow_nylium(RuleContext& ctx, BlockPos pos) {
    const auto above = physics::registry_state_of(at(ctx, pos.relative(Direction::up)));
    if (above && registry::light_dampening(*above) != 0) return false;
    bool crimson = false, warped = false;
    for (int dx = -1; dx <= 1; ++dx)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dz = -1; dz <= 1; ++dz) {
                const auto n = name_of(at(ctx, {pos.x + dx, pos.y + dy, pos.z + dz}));
                crimson |= n == "crimson_nylium";
                warped |= n == "warped_nylium";
            }
    if (!crimson && !warped) return false;
    if (crimson && warped) crimson = ctx.random_int(2) == 0;
    set_block(ctx, pos, named(ctx, crimson ? "crimson_nylium" : "warped_nylium"));
    return true;
}
bool spread_beside(RuleContext& ctx, BlockPos pos, BlockState plant) {
    constexpr std::array sides{Direction::north, Direction::east, Direction::south, Direction::west};
    const auto takes = [&](Direction d) { return free(ctx, pos.relative(d)) && supported_at(ctx, pos.relative(d), plant); };
    if (std::ranges::none_of(sides, takes)) return false;
    for (const auto d : shuffled(ctx, sides))
        if (takes(d)) return set_block(ctx, pos.relative(d), plant), true;
    return false;
}

bool live_coral_below(RuleContext& ctx, BlockPos pos) {
    const auto below = at(ctx, pos.relative(Direction::down));
    return living_coral(below) && name_of(below).ends_with("_coral_block");
}

bool spread_pickles(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (value_of(s, "waterlogged") != "true" || !live_coral_below(ctx, pos)) return false;
    for (int dx = -2; dx <= 2; ++dx)
        for (int dz = std::abs(dx) - 2; dz <= 2 - std::abs(dx); ++dz) {
            for (const int y : {pos.y - 1, pos.y}) {
                if (ctx.random_int(6) != 0) continue;
                const BlockPos to{pos.x + dx, y, pos.z + dz};
                if (!water_source(at(ctx, to)) || !live_coral_below(ctx, to)) continue;
                const auto count = ctx.random_int(4) + 1;
                set_block(ctx, to, named(ctx, "sea_pickle", {{"pickles", std::to_string(count)}, {"waterlogged", "true"}}));
            }
        }
    set_block_quiet(ctx, pos, with(s, "pickles", "4"));
    return true;
}
} // namespace

std::optional<bool> bone_meal(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!s.is(BlockType::other)) return std::nullopt;
    const auto n = name_of(s);
    const auto up = pos.relative(Direction::up), down = pos.relative(Direction::down);
    if (n == "short_grass" || n == "fern") {
        if (!free(ctx, up)) return false;
        const auto tall = n == "fern" ? "large_fern" : "tall_grass";
        set_block_quiet(ctx, pos, named(ctx, tall, {{"half", "lower"}}));
        set_block_quiet(ctx, up, named(ctx, tall, {{"half", "upper"}}));
        return true;
    }
    if (n == "short_dry_grass") {
        set_block_quiet(ctx, pos, named(ctx, "tall_dry_grass"));
        return true;
    }
    if (n == "tall_dry_grass" || n == "bush" || n == "firefly_bush")
        return spread_beside(ctx, pos, named(ctx, n == "tall_dry_grass" ? "short_dry_grass" : n));
    if (n == "seagrass") {
        if (!water_source(at(ctx, up))) return false;
        set_block_quiet(ctx, pos, named(ctx, "tall_seagrass", {{"half", "lower"}}));
        set_block_quiet(ctx, up, named(ctx, "tall_seagrass", {{"half", "upper"}}));
        return true;
    }
    if (n == "sunflower" || n == "lilac" || n == "rose_bush" || n == "peony") {
        if (const auto item = items::by_name("minecraft:" + std::string(n))) pop_resource(ctx, pos, ItemStack{*item, 1});
        return true;
    }
    if (n == "rooted_dirt" || n == "mangrove_leaves") {
        if (!free(ctx, down)) return false;
        if (n == "rooted_dirt") set_block(ctx, down, named(ctx, "hanging_roots"));
        else set_block_quiet(ctx, down, with(with(named(ctx, "mangrove_propagule"), "hanging", "true"), "age", "0"));
        return true;
    }
    if (n == "mangrove_propagule" && value_of(s, "hanging") == "true") {
        const int age = std::stoi(value_of(s, "age"));
        if (age >= 4) return false;
        set_block_quiet(ctx, pos, with(s, "age", std::to_string(age + 1)));
        return true;
    }
    if (sapling(s)) return sapling_bone_meal(ctx, pos, s);
    if (const auto ground = ground_bone_meal(ctx, pos, s)) return *ground;
    if (fungus(s)) return fungus_bone_meal(ctx, pos, s);
    if (n == "azalea" || n == "flowering_azalea") return azalea_bone_meal(ctx, pos, s);
    if (n == "pale_hanging_moss") {
        auto tip = pos;
        while (name_of(at(ctx, tip.relative(Direction::down))) == n) tip = tip.relative(Direction::down);
        const auto below = tip.relative(Direction::down);
        if (!free(ctx, below)) return false;
        set_block(ctx, below, with(named(ctx, n), "tip", "true"));
        return true;
    }
    if (n == "netherrack") return grow_nylium(ctx, pos);
    if (n == "pale_moss_carpet") return grow_carpet(ctx, pos, s);
    if (n == "sea_pickle") return spread_pickles(ctx, pos, s);
    if (n == "glow_lichen") return spread_lichen(ctx, pos, s);
    return std::nullopt;
}

} // namespace circuit::gameplay::detail::growth

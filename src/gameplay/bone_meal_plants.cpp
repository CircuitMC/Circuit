// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <algorithm>
#include <array>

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
//   turn tall (meal_carpet).
namespace circuit::gameplay::detail::growth {
namespace {
constexpr std::array<Direction, 6> directions{Direction::down, Direction::up, Direction::north, Direction::south, Direction::west, Direction::east};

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
bool free(RuleContext& ctx, BlockPos pos) { return ctx.world().contains_y(pos.y) && ctx.block(pos).is_air(); }

std::array<Direction, 6> shuffled(RuleContext& ctx) {
    auto out = directions;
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
    const auto on = at(ctx, pos.relative(d));
    const auto face = contracts::opposite(d);
    const auto state = physics::registry_state_of(on);
    return face_sturdy(on, face) || (state && registry::face_covered(*state, face));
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
    for (const auto from : shuffled(ctx)) {
        if (!lies(s, from)) continue;
        for (const auto d : shuffled(ctx)) {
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
bool holds_face(RuleContext& ctx, BlockPos pos, Direction d) {
    const auto on = at(ctx, pos.relative(d));
    const auto face = contracts::opposite(d);
    const auto state = physics::registry_state_of(on);
    return face_sturdy(on, face) || (state && registry::face_covered(*state, face));
}

bool grow_carpet(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto up = pos.relative(Direction::up);
    if (value_of(s, "bottom") != "true" || !free(ctx, up)) return false;
    auto above = with(named(ctx, "pale_moss_carpet"), "bottom", "false");
    auto base = s;
    bool any = false;
    for (const auto d : {Direction::north, Direction::south, Direction::west, Direction::east}) {
        if (value_of(s, key_of(d)) == "none" || !holds_face(ctx, up, d)) continue;
        above = with(above, key_of(d), "low");
        base = with(base, key_of(d), "tall");
        any = true;
    }
    if (!any) return false;
    set_block(ctx, up, above);
    if (ctx.block(pos) == s) set_block_quiet(ctx, pos, base);
    return true;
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
    if (n == "glow_lichen") return spread_lichen(ctx, pos, s);
    return std::nullopt;
}

} // namespace circuit::gameplay::detail::growth

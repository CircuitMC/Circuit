// SPDX-License-Identifier: AGPL-3.0-only
#include "block_items.hpp"
#include "catalyst.hpp"
#include "growth.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <string>

// What a click with a block item puts into the world, as both official servers
// answered a protocol client (tools/probe/topics/blocks/placing_*.json;
// tests/fixtures/placement/scenes-*.txt). A block goes down in its default
// state, waterlogged in a water source, unless it is one of these:
// - a light block is dry;
// - leaves are persistent and know their distance to a log at once;
// - corals and their fans are waterlogged in falling water too, and need a
//   sturdy top, a wall fan a sturdy side;
// - amethyst points out of the clicked face, which must be sturdy;
// - a mushroom block closes its faces toward others of its kind;
// - a vault faces the player;
// - farmland and dirt paths under a solid block are dirt;
// - glow lichen, vines, cocoa, wall fans, and torches, signs, banners, heads,
//   ladders, lanterns, buttons and levers try the clicked block first and then
//   the blocks around by the player's view;
// - pointed dripstone points away from the floor or ceiling the player looks
//   toward, else the other way, and joins a tip that points at it unless the
//   player sneaks;
// - leaf litter, petals, wildflowers and sea pickles put into their own kind
//   are one more of them, up to four, unless the player sneaks;
// - a pale moss carpet has a low wall on every side that holds one, and with
//   nextBoolean() for each of them a second one above;
// - crops need light 8 or more beside their ground, sea grass a full cell
//   of water, lily pads and frogspawn are put on water by using the item.
namespace circuit::gameplay::detail::block_items {
namespace {
using growth::at;
using growth::key_of;
using growth::name_of;
using growth::value_of;
using growth::with;

constexpr std::array<std::pair<std::string_view, std::string_view>, 12> planted{{
    {"minecraft:string", "tripwire"}, {"minecraft:bamboo", "bamboo_sapling"}, {"minecraft:glow_berries", "cave_vines"},
    {"minecraft:sweet_berries", "sweet_berry_bush"}, {"minecraft:cocoa_beans", "cocoa"}, {"minecraft:pumpkin_seeds", "pumpkin_stem"},
    {"minecraft:melon_seeds", "melon_stem"}, {"minecraft:carrot", "carrots"}, {"minecraft:potato", "potatoes"},
    {"minecraft:beetroot_seeds", "beetroots"}, {"minecraft:torchflower_seeds", "torchflower_crop"}, {"minecraft:pitcher_pod", "pitcher_crop"}}};

constexpr std::array<std::string_view, 4> cocoa_logs{"jungle_log", "jungle_wood", "stripped_jungle_log", "stripped_jungle_wood"};

bool amethyst(std::string_view n) { return n == "amethyst_cluster" || n.ends_with("_amethyst_bud"); }
bool mushroom(std::string_view n) { return n == "brown_mushroom_block" || n == "red_mushroom_block" || n == "mushroom_stem"; }
bool coral(std::string_view n) { return n.ends_with("_coral") || n.ends_with("_coral_fan"); }

// The property that counts the pieces in one cell.
std::string_view pieces(std::string_view n) {
    return n == "leaf_litter" ? "segment_amount" : n == "pink_petals" || n == "wildflowers" ? "flower_amount" : n == "sea_pickle" ? "pickles" : "";
}

// The state of a registry state whose block may have rules of its own.
BlockState modeled(BlockState s) {
    const auto own = physics::modeled_state_of(s.registry_state());
    return own ? *own : s;
}

std::string_view toward_player(const contracts::PlayerUse& use) { return key_of(contracts::opposite(use.horizontal)); }

// Whether the block can stand at `pos`.
bool stands(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto n = name_of(s);
    const auto below = at(ctx, pos.relative(Direction::down));
    if (needs_support(s)) return supported_at(ctx, pos, s) && !growth::too_dark(ctx, pos, s);
    if (n.ends_with("_coral")) return face_sturdy(ctx, below, Direction::up);
    if (growth::sea_plant(s)) return growth::sea_ground(below);
    if (n == "chorus_plant" || n == "chorus_flower") return growth::chorus_supported(ctx, pos, s);
    if (n == "pitcher_crop" && growth::too_dark(ctx, pos, s)) return false;
    if (n == "frogspawn") return nests::surface(ctx, pos);
    if (n == "leaf_litter" || n == "cactus_flower" || n == "pitcher_plant" || n == "pitcher_crop")
        return growth::stands_on(s, below, ctx.bundle().schema.content_release);
    if (n == "pale_moss_carpet") return !below.is_air();
    return true;
}

std::optional<BlockState> dripstone(RuleContext& ctx, BlockState s, const contracts::PlayerUse& use, BlockPos target) {
    const auto view = by_view(ctx, use);
    const auto nearest = std::ranges::find_if(view, [](Direction d) { return !contracts::is_horizontal(d); });
    for (const auto tip : {contracts::opposite(*nearest), *nearest}) {
        s = with(s, "vertical_direction", key_of(tip));
        if (dripstone_supported(ctx, target, s)) return with(s, "thickness", dripstone_thickness(ctx, target, tip, !use.sneaking));
    }
    return std::nullopt;
}

std::optional<BlockState> vine(RuleContext& ctx, BlockState s, const contracts::PlayerUse& use, BlockPos target) {
    const auto here = ctx.block(target);
    if (name_of(here) == "vine") s = here;
    return toward_support(ctx, use, target, [&](Direction d) -> std::optional<BlockState> {
        if (d == Direction::down || value_of(s, key_of(d)) == "true" || !growth::vine_holds(ctx, target, d)) return std::nullopt;
        return with(s, key_of(d), "true");
    });
}
} // namespace

std::string_view block_name(std::string_view item) {
    if (item == "minecraft:wheat") return {};
    const auto it = std::ranges::find(planted, item, &std::pair<std::string_view, std::string_view>::first);
    return it == planted.end() ? item : it->second;
}

std::array<Direction, 6> by_view(RuleContext& ctx, const contracts::PlayerUse& use) {
    const auto* inv = ctx.peek_player(use.player);
    const double pitch = inv && inv->avatar ? inv->avatar->pitch * std::numbers::pi / 180. : 0.;
    const double yaw = use.yaw * std::numbers::pi / 180.;
    const double x = -std::sin(yaw) * std::cos(pitch), y = -std::sin(pitch), z = std::cos(yaw) * std::cos(pitch);
    using Axis = std::pair<double, Direction>;
    // Rounded, so that a view along a diagonal has equal parts: then the
    // north-south axis comes first (corner, looking 135 -70).
    const auto magnitude = [](double d) { return std::round(std::abs(d) * 1e6) / 1e6; };
    // A level view counts as one down (pointed dripstone under a clicked ceiling).
    std::array axes{Axis{magnitude(y), y > 0. ? Direction::up : Direction::down},
                    Axis{magnitude(z), z < 0. ? Direction::north : Direction::south},
                    Axis{magnitude(x), x < 0. ? Direction::west : Direction::east}};
    std::ranges::stable_sort(axes, [](const auto& a, const auto& b) { return a.first > b.first; });
    std::array<Direction, 6> out{};
    for (std::size_t i = 0; i < axes.size(); ++i) {
        out[i] = axes[i].second;
        out[5 - i] = contracts::opposite(axes[i].second);
    }
    // The command names the nearest one, whatever the avatar's pitch says.
    std::rotate(out.begin(), std::ranges::find(out, use.look), std::ranges::find(out, use.look) + 1);
    return out;
}

std::optional<BlockState> toward_support(RuleContext& ctx, const contracts::PlayerUse& use, BlockPos target,
                                         const std::function<std::optional<BlockState>(Direction)>& form) {
    if (target != use.pos)
        if (const auto first = form(contracts::opposite(use.face))) return first;
    for (const auto d : by_view(ctx, use))
        if (const auto next = form(d)) return next;
    return std::nullopt;
}

bool in_water(BlockState here) {
    return growth::water_source(here) || waterlogged(here) || growth::sea_plant(here) || is_bubble_column(here);
}

bool full_water(BlockState here) { return in_water(here) || (here.is(BlockType::water) && here.flag()); }

bool joins(std::uint32_t block, BlockState here, const contracts::PlayerUse& use) {
    const auto n = name_of(here);
    if (n.empty() || n != registry::game_name(block)) return false;
    if (n == "vine" || n == "glow_lichen")
        return std::ranges::any_of(contracts::all_directions, [&](Direction d) { return value_of(here, key_of(d)) == "false"; });
    const auto count = pieces(n);
    return !count.empty() && !use.sneaking && value_of(here, count) != "4";
}

bool known(std::uint32_t block) {
    const auto n = registry::game_name(block);
    // Lily pads and frogspawn are put on water by using the item, not on a
    // block's face; the test blocks are an operator's, and not implemented.
    return n != "lily_pad" && n != "frogspawn" && n != "test_block" && n != "test_instance_block";
}

bool piled(std::uint32_t block) { return !pieces(registry::game_name(block)).empty(); }

std::optional<BlockState> placed(RuleContext& ctx, std::uint32_t block, const contracts::PlayerUse& use, BlockPos target) {
    const auto n = registry::game_name(block);
    const auto here = ctx.block(target);
    auto s = BlockState::registered(registry::block(block).default_state);
    if (n == "glow_lichen") return catalysts::mount(ctx, target, s, use);
    if (n == "vine") return vine(ctx, s, use, target);
    // One more in the same cell, if they can stay there.
    if (const auto count = pieces(n); !count.empty() && name_of(here) == n) {
        const auto more = with(here, count, std::to_string(std::stoi(value_of(here, count)) + 1));
        return stands(ctx, target, more) ? std::optional(more) : std::nullopt;
    }
    if (n == "light") return s;
    s = with(s, "waterlogged", in_water(here) || (coral(n) && full_water(here)) ? "true" : "false");
    if (n == "pointed_dripstone") return dripstone(ctx, s, use, target);
    if (n.ends_with("_coral_fan")) {
        auto wall = std::string(n);
        wall.insert(wall.size() - 3, "wall_");
        const auto hung = with(growth::named(ctx, wall), "waterlogged", value_of(s, "waterlogged"));
        return toward_support(ctx, use, target, [&](Direction d) -> std::optional<BlockState> {
            if (d == Direction::up) return std::nullopt;
            const auto fan = modeled(contracts::is_horizontal(d) ? with(hung, "facing", key_of(contracts::opposite(d))) : s);
            return coral_supported(ctx, target, fan) ? std::optional(fan) : std::nullopt;
        });
    }
    if (n == "cocoa")
        return toward_support(ctx, use, target, [&](Direction d) -> std::optional<BlockState> {
            if (!contracts::is_horizontal(d) || !std::ranges::contains(cocoa_logs, name_of(at(ctx, target.relative(d))))) return std::nullopt;
            return with(s, "facing", key_of(d));
        });
    if (amethyst(n)) {
        if (!face_sturdy(ctx, at(ctx, target.relative(contracts::opposite(use.face))), use.face)) return std::nullopt;
        return with(s, "facing", key_of(use.face));
    }
    if (is_leaves(s)) {
        int distance = 7;
        for (const auto d : contracts::all_directions) distance = std::min(distance, leaf_distance(at(ctx, target.relative(d))) + 1);
        return with(with(s, "persistent", "true"), "distance", std::to_string(distance));
    }
    if (mushroom(n)) {
        for (const auto d : contracts::all_directions)
            if (same_block(at(ctx, target.relative(d)), s)) s = with(s, key_of(d), "false");
        return s;
    }
    if (n == "vault") return with(s, "facing", toward_player(use));
    if ((n == "farmland" || n == "dirt_path") && !keeps_farmland(at(ctx, target.relative(Direction::up)))) return growth::named(ctx, "dirt");
    if (n == "chorus_plant") s = growth::chorus_plant_at(ctx, target);
    if (n == "leaf_litter" || n == "pink_petals" || n == "wildflowers" || n == "small_dripleaf") s = with(s, "facing", toward_player(use));
    if (n == "pale_moss_carpet")
        for (const auto d : contracts::horizontal_directions)
            if (growth::holds_side(ctx, target.relative(d), d)) s = with(s, key_of(d), "low");
    if (growth::sea_plant(s) && !full_water(here)) return std::nullopt;
    return stands(ctx, target, s) ? std::optional(modeled(s)) : std::nullopt;
}

std::optional<BlockState> mounted(RuleContext& ctx, BlockState s, const contracts::PlayerUse& use, BlockPos target) {
    const bool torch = s.is(BlockType::redstone_torch) || s.is(BlockType::redstone_wall_torch);
    return toward_support(ctx, use, target, [&](Direction d) -> std::optional<BlockState> {
        const auto away = contracts::opposite(d);
        BlockState next = s;
        if (torch && d == Direction::up) return std::nullopt;
        if (torch) next = contracts::is_horizontal(d) ? blocks::wall_torch(away) : blocks::torch();
        else {
            const auto face = d == Direction::down ? blocks::LeverFace::floor : d == Direction::up ? blocks::LeverFace::ceiling : blocks::LeverFace::wall;
            next = s.with_facing(contracts::is_horizontal(d) ? away : use.horizontal).with_level(static_cast<std::uint8_t>(face));
        }
        return can_survive(ctx, target, next) ? std::optional(next) : std::nullopt;
    });
}

void raise_carpet(RuleContext& ctx, BlockPos pos) {
    const auto up = pos.relative(Direction::up);
    const auto s = ctx.block(pos);
    if (name_of(s) != "pale_moss_carpet" || !ctx.world().contains_y(up.y) || !ctx.block(up).is_air()) return;
    auto wall = with(growth::named(ctx, "pale_moss_carpet"), "bottom", "false");
    bool any = false;
    // Which sides are asked, and in what order, is not observed: only how
    // often each has a wall.
    for (const auto d : {Direction::north, Direction::south, Direction::west, Direction::east}) {
        if (value_of(s, key_of(d)) == "none" || !growth::holds_side(ctx, up.relative(d), d) || !ctx.random_boolean()) continue;
        wall = with(wall, key_of(d), "low");
        any = true;
    }
    if (any) set_block(ctx, up, wall);
}

} // namespace circuit::gameplay::detail::block_items

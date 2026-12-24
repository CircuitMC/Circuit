// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <array>
#include <string>

// Bone meal on ground (meal_grass, meal_water, meal_moss, meal_pale_moss,
// meal_crimson_nylium, meal_warped_nylium; the official 1.21.8 server, with a
// player's clicks on the ground's top).
// - Grass, and any sturdy top under water, make 128 tries. Try i starts in the
//   cell above the ground and takes i / 16 steps; a step draws nextInt(3) - 1
//   for x, nextInt(3) - 1 and nextInt(3) for y (their product, halved towards
//   zero) and nextInt(3) - 1 for z.
// - On grass a step must end over a grass block and outside a full block, or
//   the try ends. Short grass there grows tall at nextInt(10) == 0. Air takes
//   short grass, or at nextInt(8) == 0 a flower of the cell's biome: one of the
//   biome's flower features, from 1.21.5 by nextInt(their number), which the
//   data packs' state provider makes (meal_in_*). Without any, nothing grows.
// - Under water a step must end outside a full block. Water over a sturdy top
//   takes sea grass; sea grass there with water above it grows tall at
//   nextInt(10) == 0, and draws nothing without that water.
// - In a warm ocean each try draws nextInt(4) at its end, and on 0 takes an
//   entry of the block tag underwater_bonemeals in place of sea grass
//   (meal_warm_ocean): a coral or a coral fan in water over a sturdy top; a wall
//   fan faces north or else draws its facing up to four times, until it finds a
//   wall to hang on (meal_warm_pillars). A click on a block's side was not recorded there.
// - A dispenser does the same in the water in front of it.
// - Moss, pale moss and the two nyliums grow the features of the data packs in
//   the cell above; warped nylium three of them, the last at nextInt(8) == 0.
namespace circuit::gameplay::detail::growth {
namespace {
constexpr int tries = 128;

// Whether a try can pass: anything but a block that fills its cell.
bool step_open(RuleContext& ctx, BlockState s) {
    const auto boxes = physics::collision_boxes(s, ctx.bundle().schema.content_release);
    if (boxes.size() != 1) return true;
    const auto& b = boxes.front();
    return b.min_x > 0 || b.min_y > 0 || b.min_z > 0 || b.max_x < 1 || b.max_y < 1 || b.max_z < 1;
}

// The cell where try `i` ends, or nothing when a step leaves the ground.
template <class Stays>
std::optional<BlockPos> wander(RuleContext& ctx, BlockPos start, int i, Stays&& stays) {
    auto p = start;
    for (int step = 0; step < i / 16; ++step) {
        const int dx = ctx.random_int(3) - 1;
        const int side = ctx.random_int(3) - 1;
        const int dy = side * ctx.random_int(3) / 2;
        const int dz = ctx.random_int(3) - 1;
        p = {p.x + dx, p.y + dy, p.z + dz};
        if (!stays(p)) return std::nullopt;
    }
    return p;
}

void flower(RuleContext& ctx, BlockPos cell) {
    if (!ctx.data()) return;
    const auto it = ctx.data()->flowers.find(ctx.biome_at(cell));
    if (it == ctx.data()->flowers.end() || it->second.empty()) return;
    const bool picks = ctx.bundle().schema.content_release != "1.21.4";
    const auto index = picks ? ctx.random_int(static_cast<int>(it->second.size())) : 0;
    const auto& grow = *it->second[static_cast<std::size_t>(index)];
    const auto made = ctx.random_draws([&](LevelRandom& random) { return grow(cell, [&](BlockPos p) { return at(ctx, p); }, random); });
    if (!made) return;
    for (const auto& b : *made)
        if (!at(ctx, b.pos).is_unloaded() && ctx.world().contains_y(b.pos.y)) set_block_quiet(ctx, b.pos, b.state);
}

// What a try under a warm ocean plants in `cell` when not sea grass; nothing
// for a wall fan without a wall.
std::optional<BlockState> coral(RuleContext& ctx, BlockPos cell) {
    constexpr std::array<std::string_view, 5> kinds{"tube", "brain", "bubble", "fire", "horn"};
    constexpr std::array sides{Direction::north, Direction::east, Direction::south, Direction::west};
    const auto pick = static_cast<std::size_t>(ctx.random_int(16));
    if (pick == 0) return named(ctx, "seagrass");
    // Fans have block types of their own.
    const auto fan = static_cast<blocks::CoralKind>((pick - 1) % 5);
    if (pick <= 5) return with(named(ctx, std::string(kinds[pick - 1]) + "_coral"), "waterlogged", "true");
    if (pick <= 10) return blocks::coral_fan(fan, false, true);
    for (int turn = 0; turn <= 4; ++turn) {
        const auto facing = turn == 0 ? Direction::north : sides[static_cast<std::size_t>(ctx.random_int(4))];
        const auto wall = at(ctx, cell.relative(opposite(facing)));
        if (face_sturdy(wall, facing)) return blocks::coral_wall_fan(fan, facing, false, true);
    }
    return std::nullopt;
}

bool grass(RuleContext& ctx, BlockPos pos) {
    const auto above = pos.relative(Direction::up);
    if (!at(ctx, above).is_air()) return false;
    for (int i = 0; i < tries; ++i) {
        const auto cell = wander(ctx, above, i, [&](BlockPos p) {
            return name_of(at(ctx, p.relative(Direction::down))) == "grass_block" && step_open(ctx, at(ctx, p));
        });
        if (!cell) continue;
        const auto there = at(ctx, *cell);
        if (name_of(there) == "short_grass" && ctx.random_int(10) == 0) (void)bone_meal(ctx, *cell, there);
        if (!there.is_air()) continue;
        if (ctx.random_int(8) != 0) set_block_quiet(ctx, *cell, named(ctx, "short_grass"));
        else flower(ctx, *cell);
    }
    return true;
}
} // namespace

std::optional<bool> ground_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto n = name_of(s);
    const auto above = pos.relative(Direction::up);
    if (n == "grass_block") return grass(ctx, pos);
    if (n == "moss_block" || n == "pale_moss_block") {
        if (!at(ctx, above).is_air()) return false;
        (void)grow_feature(ctx, n == "moss_block" ? "moss_patch_bonemeal" : "pale_moss_patch_bonemeal", above);
        return true;
    }
    if (n == "crimson_nylium" || n == "warped_nylium") {
        if (!at(ctx, above).is_air()) return false;
        if (n == "crimson_nylium") {
            (void)grow_feature(ctx, "crimson_forest_vegetation_bonemeal", above);
            return true;
        }
        (void)grow_feature(ctx, "warped_forest_vegetation_bonemeal", above);
        (void)grow_feature(ctx, "nether_sprouts_bonemeal", above);
        if (ctx.random_int(8) == 0) (void)grow_feature(ctx, "twisting_vines_bonemeal", above);
        return true;
    }
    return std::nullopt;
}

bool water_bone_meal(RuleContext& ctx, BlockPos pos) {
    if (!live(ctx) || !water_source(at(ctx, pos))) return false;
    for (int i = 0; i < tries; ++i) {
        const auto cell = wander(ctx, pos, i, [&](BlockPos p) { return step_open(ctx, at(ctx, p)); });
        if (!cell) continue;
        const auto there = at(ctx, *cell);
        std::optional<BlockState> plant = named(ctx, "seagrass");
        if (ctx.biome_at(*cell) == "minecraft:warm_ocean" && ctx.random_int(4) == 0) plant = coral(ctx, *cell);
        if (!plant) continue;
        // A wall fan has its wall already; the others need the ground.
        if (!plant->is(BlockType::coral_wall_fan) && !sea_ground(at(ctx, cell->relative(Direction::down)))) continue;
        if (water_source(there)) set_block_quiet(ctx, *cell, *plant);
        // Only sea grass with water above it draws (meal_water_dispensers).
        else if (name_of(there) == "seagrass" && water_source(at(ctx, cell->relative(Direction::up))) && ctx.random_int(10) == 0)
            (void)bone_meal(ctx, *cell, there);
    }
    return true;
}

} // namespace circuit::gameplay::detail::growth

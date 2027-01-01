// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <algorithm>
#include <array>
#include <set>
#include <utility>
#include <vector>

// The trees, huge mushrooms and huge fungi that grow from saplings, azaleas,
// mushrooms and fungi (tree_*; the official 1.21.8 server), as the data
// packs' configured features make them (world_generator.hpp). Without the
// generator nothing grows.
// - Four of a kind in a square grow their wide tree from its north-west corner,
//   where the kind has one. A kind with two wide trees draws nextFloat() for the
//   rarer of them, whether or not it stands in a square; the others do not.
// - Any other sapling draws nextFloat() for the rarer of its two trees, even
//   when it has one or, as dark and pale oaks, none.
// - Oaks, birches and cherries near a flower grow the feature that may bear a
//   bee nest.
// - The plants go before the tree is made and come back when it finds no room.
// - Bone meal grows a sapling and an azalea at nextFloat() < 0.45, a mushroom
//   and a fungus on its own nylium at nextFloat() < 0.4.
// - A tree is written whole, its leaves at a distance of 7, before any block
//   around it changes shape. Then its leaves are numbered from the logs
//   (number_leaves), and only the outer faces of the tree update shapes. Leaves
//   inside a crown can keep a number that is too high, as on both servers.
namespace circuit::gameplay::detail::growth {
namespace {
struct Trees {
    std::string_view plant;
    float rarer = 0.0f;
    std::string_view tree{}, other{}, wide{}, other_wide{}, flowered{}, other_flowered{};
};
constexpr std::array<Trees, 11> kinds{{
    {"oak_sapling", 0.1f, "oak", "fancy_oak", {}, {}, "oak_bees_005", "fancy_oak_bees_005"},
    {"spruce_sapling", 0.5f, "spruce", {}, "mega_spruce", "mega_pine"},
    {"birch_sapling", 0.0f, "birch", {}, {}, {}, "birch_bees_005"},
    {"jungle_sapling", 0.0f, "jungle_tree_no_vine", {}, "mega_jungle_tree"},
    {"acacia_sapling", 0.0f, "acacia"},
    {"cherry_sapling", 0.0f, "cherry", {}, {}, {}, "cherry_bees_005"},
    {"dark_oak_sapling", 0.0f, {}, {}, "dark_oak"},
    {"pale_oak_sapling", 0.0f, {}, {}, "pale_oak_bonemeal"},
    {"mangrove_propagule", 0.85f, "mangrove", "tall_mangrove"},
    {"azalea", 0.0f, "azalea_tree"},
    {"flowering_azalea", 0.0f, "azalea_tree"},
}};

bool flower(std::string_view n) {
    constexpr std::array<std::string_view, 31> names{
        "dandelion", "open_eyeblossom", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip",
        "pink_tulip", "oxeye_daisy", "cornflower", "lily_of_the_valley", "wither_rose", "torchflower", "closed_eyeblossom", "sunflower",
        "lilac", "peony", "rose_bush", "pitcher_plant", "flowering_azalea_leaves", "flowering_azalea", "mangrove_propagule",
        "cherry_leaves", "pink_petals", "wildflowers", "chorus_flower", "spore_blossom", "cactus_flower"};
    return !n.empty() && std::ranges::find(names, n) != names.end();
}

bool flowers_near(RuleContext& ctx, BlockPos pos) {
    for (int dy = -1; dy <= 1; ++dy)
        for (int dz = -2; dz <= 2; ++dz)
            for (int dx = -2; dx <= 2; ++dx)
                if (flower(name_of(at(ctx, {pos.x + dx, pos.y + dy, pos.z + dz})))) return true;
    return false;
}

// A set of cells in the order the official servers walk theirs: a chained hash
// table that doubles when it is more than three quarters full.
class Cells {
public:
    void add(BlockPos p) {
        if (!held.insert({p.x, p.y, p.z}).second) return;
        rows[slot(p)].push_back(p);
        if (held.size() * 4 <= rows.size() * 3) return;
        auto old = std::exchange(rows, std::vector<std::vector<BlockPos>>(rows.size() * 2));
        for (const auto& row : old)
            for (const auto& q : row) rows[slot(q)].push_back(q);
        first = 0;
    }
    bool empty() const { return held.empty(); }
    BlockPos take() {
        while (rows[first].empty()) ++first;
        const auto p = rows[first].front();
        rows[first].erase(rows[first].begin());
        held.erase({p.x, p.y, p.z});
        return p;
    }
private:
    std::size_t slot(BlockPos p) {
        const auto h = (static_cast<std::uint32_t>(p.y) + static_cast<std::uint32_t>(p.z) * 31) * 31 + static_cast<std::uint32_t>(p.x);
        const auto i = (h ^ (h >> 16)) & (rows.size() - 1);
        first = std::min(first, i);
        return i;
    }
    std::vector<std::vector<BlockPos>> rows = std::vector<std::vector<BlockPos>>(16);
    std::set<std::array<int, 3>> held;
    std::size_t first = 0;
};

void put(RuleContext& ctx, BlockPos pos, BlockState next) {
    const auto old = ctx.block(pos);
    if (old == next) return;
    ctx.write_block(pos, next);
    ctx.record(contracts::TraceKind::block_changed, pos, old.raw(), next.raw());
    on_placed(ctx, pos, next, old);
}

// Numbers the leaves of a new tree by their steps from its logs: one set of
// cells per distance, nearest first. A leaf that sits in two sets is written
// twice, and the later, higher number stays. All of the 2,861 numbers written
// in ten recorded trees come out in the same order. Leaves of other trees
// inside the box around this one are numbered with it. Returns the cells it
// went through, this tree's logs and the other tree's included.
std::set<std::array<int, 3>> number_leaves(RuleContext& ctx, std::span<const GrownBlock> tree) {
    constexpr int reach = 7;
    std::array<Cells, reach> sets;
    BlockPos low = tree.front().pos, high = low;
    for (const auto& b : tree) {
        low = {std::min(low.x, b.pos.x), std::min(low.y, b.pos.y), std::min(low.z, b.pos.z)};
        high = {std::max(high.x, b.pos.x), std::max(high.y, b.pos.y), std::max(high.z, b.pos.z)};
        if (leaf_distance(b.state) == 0) sets[0].add(b.pos);
    }
    std::set<std::array<int, 3>> done;
    for (int distance = 0; distance < reach;) {
        auto& set = sets[static_cast<std::size_t>(distance)];
        if (set.empty()) {
            ++distance;
            continue;
        }
        const auto pos = set.take();
        const auto s = ctx.block(pos);
        if (distance && is_leaves(s)) put(ctx, pos, with(s, "distance", std::to_string(distance)));
        done.insert({pos.x, pos.y, pos.z});
        for (const auto d : {Direction::down, Direction::up, Direction::north, Direction::south, Direction::west, Direction::east}) {
            const auto next = pos.relative(d);
            if (next.x < low.x || next.y < low.y || next.z < low.z || next.x > high.x || next.y > high.y || next.z > high.z ||
                done.contains({next.x, next.y, next.z})) continue;
            const auto beside = ctx.block(next);
            const int own = leaf_distance(beside);
            if (own != 0 && !is_leaves(beside)) continue;
            const int step = std::min(own, distance + 1);
            if (step >= reach) continue;
            sets[static_cast<std::size_t>(step)].add(next);
            distance = std::min(distance, step);
        }
    }
    return done;
}

// Makes the feature at `pos` after `cleared` went, or puts those back.
bool make(RuleContext& ctx, std::string_view id, BlockPos pos, std::span<const BlockPos> cleared, bool tree = true) {
    std::array<BlockState, 4> before{};
    for (std::size_t i = 0; i < cleared.size(); ++i) {
        before[i] = ctx.block(cleared[i]);
        set_block_quiet(ctx, cleared[i], waterlogged(before[i]) ? blocks::water_source() : blocks::air());
    }
    if (grow_feature(ctx, id, pos, tree)) return true;
    for (std::size_t i = 0; i < cleared.size(); ++i) set_block_quiet(ctx, cleared[i], before[i]);
    return false;
}
// The outer faces of a tree and of the leaves numbered with it, each as the
// cell inside and the one beside it: scans along z, y and then x, their rows by x and y, z and x, and y and z.
// Seven recorded trees woke their leaves in this order (tree_random_*,
// tree_jungle_four).
std::vector<std::pair<BlockPos, BlockPos>> outer_faces(const std::vector<GrownBlock>& blocks, std::set<std::array<int, 3>> shape) {
    for (const auto& b : blocks) shape.insert({b.pos.x, b.pos.y, b.pos.z});
    std::vector<std::pair<BlockPos, BlockPos>> out;
    for (const auto& [outer, inner, along] : {std::array{0, 1, 2}, std::array{2, 0, 1}, std::array{1, 2, 0}}) {
        std::vector<std::array<int, 3>> rows;
        for (const auto& c : shape) rows.push_back({c[outer], c[inner], c[along]});
        std::ranges::sort(rows);
        for (const auto& row : rows)
            for (const int step : {-1, 1}) {
                std::array<int, 3> in{}, beside{};
                in[outer] = beside[outer] = row[0];
                in[inner] = beside[inner] = row[1];
                in[along] = row[2];
                beside[along] = row[2] + step;
                if (!shape.contains(beside)) out.push_back({{in[0], in[1], in[2]}, {beside[0], beside[1], beside[2]}});
            }
    }
    return out;
}

} // namespace

bool grow_feature(RuleContext& ctx, std::string_view id, BlockPos pos, bool tree) {
    const auto* generator = ctx.generator();
    if (!generator) return false;
    // Huge fungi and mushrooms keep the write order too, but update
    // shapes as each block goes in, without a tree's numbering pass.
    const bool huge = id.ends_with("_mushroom") || id.ends_with("_fungus_planted");
    const GenerationWindow window{[&](contracts::ChunkPos chunk) { return ctx.chunk_generation(chunk).has_value(); },
                                  [&](BlockPos p) {
                                      // Outside the build height there is room; `ctx.block` reads as unloaded there.
                                      return ctx.world().contains_y(p.y) ? ctx.block(p) : blocks::air();
                                  }, [&](BlockPos p) { return ctx.biome_at(p); }, 0, tree || huge};
    auto made = ctx.random_draws([&](LevelRandom& random) {
        return generator->feature(ctx.dimension(), "minecraft:" + std::string(id), pos, window, random);
    });
    if (!made) return false;
    std::erase_if(made->blocks, [&](const GrownBlock& b) {
        return !ctx.world().contains_y(b.pos.y) || ctx.block(b.pos).is_unloaded();
    });
    for (const auto& b : made->blocks)
        if (b.object && b.object->loot && !can_open_loot(ctx.data(), b.object->loot)) return false;
    for (const auto& b : made->blocks) {
        if (tree) put(ctx, b.pos, is_leaves(b.state) ? with(b.state, "distance", "7") : b.state);
        else set_block_quiet(ctx, b.pos, b.state);
        if (!b.object) continue;
        if (!ctx.block_entity(b.pos)) ctx.create_block_entity(b.pos, b.state.type());
        if (auto* entity = ctx.block_entity(b.pos)) {
            // The level's own place in its order of block entities stays.
            const auto order = entity->order;
            *entity = *b.object;
            entity->order = order;
        }
    }
    if (!tree || made->blocks.empty()) return true;
    auto numbered = number_leaves(ctx, made->blocks);
    for (const auto& [inside, beside] : outer_faces(made->blocks, std::move(numbered))) {
        notify_shape(ctx, inside, beside);
        // What a tree takes the hold from goes without drops (a poppy in
        // tree_flower_reach).
        ctx.updater().dropless = beside;
        notify_shape(ctx, beside, inside);
        ctx.updater().dropless.reset();
    }
    return true;
}

void grow_tree(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto n = name_of(s);
    const auto kind = std::ranges::find(kinds, n, &Trees::plant);
    if (kind == kinds.end() || !ctx.generator()) return;
    const auto wide = !kind->other_wide.empty() && ctx.random_float() < kind->rarer ? kind->other_wide : kind->wide;
    if (!wide.empty())
        for (int dx = 0; dx >= -1; --dx)
            for (int dz = 0; dz >= -1; --dz) {
                const BlockPos corner{pos.x + dx, pos.y, pos.z + dz};
                const std::array<BlockPos, 4> square{corner, corner.relative(Direction::east), corner.relative(Direction::south),
                                                     corner.relative(Direction::south).relative(Direction::east)};
                if (!std::ranges::all_of(square, [&](BlockPos p) { return name_of(at(ctx, p)) == n; })) continue;
                (void)make(ctx, wide, corner, square);
                return;
            }
    const bool rarer = ctx.random_float() < kind->rarer;
    const bool flowers = !kind->flowered.empty() && flowers_near(ctx, pos);
    const auto id = flowers ? (rarer ? kind->other_flowered : kind->flowered) : rarer && !kind->other.empty() ? kind->other : kind->tree;
    if (!id.empty()) (void)make(ctx, id, pos, std::array{pos});
}

bool fungus(BlockState s) {
    const auto n = name_of(s);
    return n == "brown_mushroom" || n == "red_mushroom" || n == "crimson_fungus" || n == "warped_fungus";
}

std::optional<bool> fungus_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto n = name_of(s);
    if (n.ends_with("_mushroom")) {
        // The first roll and use of the meal belong to the plant. Only
        // clear the mushroom for a feature if there is a generator to try.
        if (static_cast<double>(ctx.random_float()) < 0.4 && ctx.generator())
            (void)make(ctx, n == "brown_mushroom" ? "huge_brown_mushroom" : "huge_red_mushroom", pos, std::array{pos}, false);
        return true;
    }
    const bool crimson = n == "crimson_fungus";
    if (name_of(at(ctx, pos.relative(Direction::down))) != (crimson ? "crimson_nylium" : "warped_nylium")) return false;
    if (static_cast<double>(ctx.random_float()) < 0.4)
        (void)grow_feature(ctx, crimson ? "crimson_fungus_planted" : "warped_fungus_planted", pos);
    return true;
}

bool azalea_bone_meal(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (static_cast<double>(ctx.random_float()) < 0.45) grow_tree(ctx, pos, s);
    return true;
}

} // namespace circuit::gameplay::detail::growth

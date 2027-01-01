// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include "internal.hpp"
#include <algorithm>
#include <array>
#include <map>
#include <string>

namespace circuit::gameplay::detail {
namespace {
// Fluids as the target version describes them in amounts: a source or falling
// fluid has 8, flowing fluid at level l has 8 - l. Water loses 1 a block,
// looks 4 blocks ahead for a drop and moves every 5 ticks (water_channel,
// water_drop, water_washes, water_torch_button); lava in the overworld loses
// 2, looks 2 blocks ahead and moves every 30 (lava_flow). Each forms sources
// between two of its sources when its game rule says so (fluid_sources).
struct Fluid {
    bool lava;
    int drop;
    int slope_find_distance;
    std::uint32_t delay;
    std::string_view sources_rule;
    bool plants = false; // kelp and sea grass hold and spread water (attached_support)
};
constexpr Fluid water{false, 1, 4, 5, "waterSourceConversion"};
constexpr Fluid planted_water{false, 1, 4, 5, "waterSourceConversion", true};
constexpr Fluid lava{true, 2, 2, 30, "lavaSourceConversion"};
constexpr Fluid hot_lava{true, 1, 4, 10, "lavaSourceConversion"};

const Fluid& water_in(RuleContext& ctx) { return growth::live(ctx) ? planted_water : water; }
const Fluid& lava_in(RuleContext& ctx) {
    return ctx.bundle().rules->id == contracts::portal_rules &&
           ctx.dimension() == contracts::DimensionId::the_nether ? hot_lava : lava;
}
constexpr std::array<Direction, 4> plane{Direction::north, Direction::east, Direction::south, Direction::west};

// Lava is a registry block: its states by level (0 source, 1-7 flowing, 8-15
// falling), and the blocks it hardens into.
struct LavaStates {
    std::uint32_t block{};
    std::array<std::uint32_t, 16> by_level{};
    BlockState cobblestone, basalt;
    std::uint32_t soul_soil{}, blue_ice{};
};
const LavaStates& lava_states() {
    static const LavaStates out = [] {
        LavaStates t;
        const auto release = registry::releases().front();
        const auto find = [&](std::string_view name) { return *registry::find_block(release, name); };
        t.block = find("lava");
        for (std::uint32_t l = 0; l < 16; ++l)
            t.by_level[l] = *registry::state_of(t.block, std::array{registry::Property{"level", std::to_string(l)}});
        t.cobblestone = BlockState::registered(registry::block(find("cobblestone")).default_state);
        t.basalt = BlockState::registered(*registry::state_of(find("basalt"), std::array{registry::Property{"axis", "y"}}));
        t.soul_soil = find("soul_soil");
        t.blue_ice = find("blue_ice");
        return t;
    }();
    return out;
}
bool is_block(BlockState s, std::uint32_t block) {
    return s.is(BlockType::other) && registry::block_of(s.registry_state()) == block;
}
// A lava state's level, or -1 for any other state.
int lava_level(BlockState s) {
    if (!is_block(s, lava_states().block)) return -1;
    const auto& by_level = lava_states().by_level;
    return static_cast<int>(std::ranges::find(by_level, s.registry_state()) - by_level.begin());
}
BlockState lava_state(int level) { return BlockState::registered(lava_states().by_level[static_cast<std::size_t>(level)]); }

struct BubbleStates {
    BlockState rising, dragging, sand, magma;
};

const BubbleStates& bubbles() {
    static const BubbleStates states = [] {
        const auto release = registry::releases().front();
        const auto find = [&](std::string_view name) { return *registry::find_block(release, name); };
        const auto column = [&](const char* drag) {
            return BlockState::registered(*registry::state_of(find("bubble_column"), std::array{registry::Property{"drag", drag}}));
        };
        return BubbleStates{column("false"), column("true"), BlockState::registered(registry::block(find("soul_sand")).default_state),
                            BlockState::registered(registry::block(find("magma_block")).default_state)};
    }();
    return states;
}

// Water cannot wash away the source inside a bubble column.
bool water_in_block(BlockState s) { return is_bubble_column(s) || waterlogged(s); }
bool water_in_block(const Fluid& f, BlockState s) { return water_in_block(s) || (f.plants && growth::sea_plant(s)); }
bool is_of(const Fluid& f, BlockState s) { return f.lava ? lava_level(s) >= 0 : s.is(BlockType::water) || water_in_block(f, s); }
bool is_source(const Fluid& f, BlockState s) {
    return f.lava ? lava_level(s) == 0 : (s.is(BlockType::water) && s.level() == 0 && !s.flag()) || water_in_block(f, s);
}
bool is_falling(const Fluid& f, BlockState s) { return f.lava ? lava_level(s) >= 8 : s.is(BlockType::water) && s.flag(); }
int amount(const Fluid& f, BlockState s) {
    if (!is_of(f, s)) return 0;
    if (water_in_block(f, s)) return 8;
    const int level = f.lava ? lava_level(s) : (s.flag() ? 8 : s.level());
    return level == 0 || level >= 8 ? 8 : 8 - level; // sources and falling fluid: 8
}

// Fluid passes between two cells unless the collision shape of either covers
// its whole face between them (waterlogged_flow: a stair's back, an open
// trapdoor, a full waterlogged block).
bool covered(BlockState s, Direction face) {
    const auto state = physics::registry_state_of(s);
    return state && registry::face_covered(*state, face);
}
bool passes(BlockState from, Direction d, BlockState to) { return !covered(from, d) && !covered(to, contracts::opposite(d)); }

// Two shapes can also cover the face between them together: a stair's low
// half below a top slab (random_cells_a).
bool joined(RuleContext& ctx, BlockState from, Direction d, BlockState to) {
    if (!growth::live(ctx) || from.is_air() || to.is_air() || from.is(BlockType::water) || to.is(BlockType::water)) return false;
    const auto& release = ctx.bundle().schema.content_release;
    const auto near = physics::collision_boxes(from, release), far = physics::collision_boxes(to, release);
    if (near.empty() || far.empty()) return false;
    const auto step = contracts::offset(d);
    const int axis = step.dx ? 0 : step.dy ? 1 : 2;
    const bool up = step.dx + step.dy + step.dz > 0;
    std::array<bool, 256> filled{};
    const auto cover = [&](const registry::Box& b, bool high) {
        const std::array<double, 3> lo{b.min_x, b.min_y, b.min_z}, hi{b.max_x, b.max_y, b.max_z};
        if (high ? hi[axis] < 1. : lo[axis] > 0.) return;
        const int u = axis == 0 ? 1 : 0, v = axis == 2 ? 1 : 2;
        for (int i = 0; i < 16; ++i)
            for (int k = 0; k < 16; ++k) {
                const double p = (i + .5) / 16., q = (k + .5) / 16.;
                if (lo[u] <= p && p <= hi[u] && lo[v] <= q && q <= hi[v]) filled[static_cast<std::size_t>(16 * i + k)] = true;
            }
    };
    for (const auto& b : near) cover(b, up);
    for (const auto& b : far) cover(b, !up);
    return std::ranges::all_of(filled, [](bool f) { return f; });
}
bool passes(RuleContext& ctx, BlockState from, Direction d, BlockState to) { return passes(from, d, to) && !joined(ctx, from, d, to); }
BlockState source(const Fluid& f) { return f.lava ? lava_state(0) : blocks::water_source(); }
BlockState falling(const Fluid& f) { return f.lava ? lava_state(8) : blocks::water_falling(); }
BlockState flowing(const Fluid& f, int k) {
    return f.lava ? lava_state(8 - k) : blocks::water_flowing(static_cast<std::uint8_t>(8 - k));
}

// Registry blocks fluids flow into, washing them away, as both official
// servers do for every state (tests/fixtures/collision/flows-*.txt): those
// that do not block motion (solid ones but cobwebs and bamboo saplings) and
// hold no water (a waterlogged property, kelp and seagrass), but portals and
// structure voids.
bool washed(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    static const std::vector<bool> table = [] {
        std::vector<bool> out(registry::state_count() + 1);
        for (std::uint32_t b = 0; b < registry::block_count(); ++b) {
            const auto info = registry::block(b);
            const auto name = info.name;
            if (name == "nether_portal" || name == "end_portal" || name == "end_gateway" || name == "structure_void" || name == "kelp"
                || name == "kelp_plant" || name == "bubble_column" || name == "seagrass" || name == "tall_seagrass" || name == "lava" || name == "water")
                continue;
            for (std::uint32_t state = info.first_state; state < info.first_state + info.state_count; ++state) {
                if (registry::solid(state) && name != "cobweb" && name != "bamboo_sapling") continue;
                const auto props = registry::properties(state);
                out[state] = std::ranges::none_of(props, [](const auto& p) { return p.first == "waterlogged"; });
            }
        }
        return out;
    }();
    const auto state = s.registry_state();
    return state < table.size() && table[state];
}

// The fluid can stand in the block: air, the fluid itself and the blocks it
// washes away (lava destroys them without drops: lava_water).
bool holds(const Fluid& f, BlockState s) { return s.is_air() || is_of(f, s) || washed_away(s.type()) || washed(s); }
// The fluid may flow into the block: it holds the fluid and is no source of
// it. Lava also flows down into water, which becomes stone.
bool passable(const Fluid& f, BlockState s, bool down = false) {
    if (f.lava && down && s.is(BlockType::water)) return true;
    return holds(f, s) && !is_source(f, s);
}
// Only cells without the fluid take new flowing fluid from a side; flowing
// fluid changes through its own ticks.
bool replaceable_by_flow(const Fluid& f, BlockState s) { return !is_of(f, s); }

// Fluid a cell would hold from its neighbors: a source between two sources on
// solid ground or above a source (where the game rule allows it), falling
// fluid below the fluid, else its strongest neighbor's less the drop.
BlockState new_liquid(RuleContext& ctx, const Fluid& f, BlockPos pos) {
    int best = 0, sources = 0;
    const auto here = ctx.block(pos);
    for (const auto d : plane) {
        const auto n = ctx.block(pos.relative(d));
        if (!is_of(f, n) || !passes(ctx, here, d, n)) continue;
        if (is_source(f, n)) ++sources;
        best = std::max(best, amount(f, n));
    }
    // Versions without the game rule: water forms sources, lava none.
    const bool forms = ctx.bundle().schema.game_rule(f.sources_rule) ? ctx.game_rule(f.sources_rule) != 0 : !f.lava;
    if (sources >= 2 && forms) {
        const auto below = ctx.block(pos.relative(Direction::down));
        if (is_solid(below) || is_source(f, below)) return source(f);
    }
    if (const auto above = ctx.block(pos.relative(Direction::up)); is_of(f, above) && passes(ctx, here, Direction::up, above)) return falling(f);
    const int k = best - f.drop;
    if (k <= 0) return blocks::air();
    return flowing(f, k);
}

// A dry block that can hold water takes it where a source would form
// (left_cells).
bool soaks(RuleContext& ctx, const Fluid& f, BlockPos pos, BlockState s) {
    return !f.lava && growth::live(ctx) && floods(s) && is_source(f, new_liquid(ctx, f, pos));
}

// Water looks for a hole beyond lava as well, without replacing it (left_cells).
bool crosses(RuleContext& ctx, const Fluid& f, BlockState s) { return !f.lava && growth::live(ctx) && is_lava(s); }

// The fluid could flow down from `pos`.
bool is_hole(RuleContext& ctx, const Fluid& f, BlockPos pos) {
    const auto below = ctx.block(pos.relative(Direction::down));
    // Water heads for lava as for a hole, though it only hardens it (left_cells).
    return (holds(f, below) || (f.lava ? below.is(BlockType::water) : growth::live(ctx) && is_lava(below))) && passes(ctx, ctx.block(pos), Direction::down, below);
}

// Steps from `pos` to the nearest hole within reach, not going back the way it came.
int slope_distance(RuleContext& ctx, const Fluid& f, BlockPos pos, int depth, Direction from) {
    int best = 1000;
    for (const auto d : plane) {
        if (d == from) continue;
        const auto next = pos.relative(d);
        const auto there = ctx.block(next);
        if ((!passable(f, there) && !crosses(ctx, f, there)) || !passes(ctx, ctx.block(pos), d, there)) continue;
        if (is_hole(ctx, f, next)) return depth;
        if (depth >= f.slope_find_distance) continue;
        best = std::min(best, slope_distance(ctx, f, next, depth + 1, contracts::opposite(d)));
    }
    return best;
}

void spread_to(RuleContext& ctx, const Fluid& f, BlockPos pos, BlockState fluid) {
    const auto there = ctx.block(pos);
    // Lava flowing down into water makes stone (lava_water).
    if (f.lava && there.is(BlockType::water)) {
        set_block(ctx, pos, blocks::stone());
        return;
    }
    if (!f.lava && growth::live(ctx) && is_source(f, fluid) && floods(there)) {
        pour_fluid(ctx, pos, false);
        return;
    }
    if (!f.lava && !there.is_air() && !is_of(f, there)) drop_items(ctx, pos, there);
    set_block(ctx, pos, fluid);
}

// Sides the fluid spreads to: toward the nearest holes if any is in reach,
// else all. Spreads in the order north, south, west, east.
void spread_to_sides(RuleContext& ctx, const Fluid& f, BlockPos pos, BlockState s) {
    if (!is_falling(f, s) && amount(f, s) - f.drop <= 0) return;
    int best = 1000;
    std::map<Direction, BlockState> out; // Direction order: north, south, west, east
    for (const auto d : plane) {
        const auto p = pos.relative(d);
        const auto there = ctx.block(p);
        if ((!passable(f, there) && !crosses(ctx, f, there) && !soaks(ctx, f, p, there)) || !passes(ctx, s, d, there)) continue;
        const auto fresh = new_liquid(ctx, f, p);
        const int j = is_hole(ctx, f, p) ? 0 : slope_distance(ctx, f, p, 1, contracts::opposite(d));
        if (j < best) out.clear();
        if (j <= best) {
            if (replaceable_by_flow(f, there) && !crosses(ctx, f, there)) out[d] = fresh;
            best = j;
        }
    }
    for (const auto& [d, fluid] : out) spread_to(ctx, f, pos.relative(d), fluid);
}

void spread(RuleContext& ctx, const Fluid& f, BlockPos pos, BlockState s) {
    const auto below = pos.relative(Direction::down);
    const auto under = ctx.block(below);
    if ((passable(f, under, true) || soaks(ctx, f, below, under)) && replaceable_by_flow(f, under) && passes(ctx, s, Direction::down, under)) {
        spread_to(ctx, f, below, new_liquid(ctx, f, below));
        int sources = 0;
        for (const auto d : plane) {
            const auto n = ctx.block(pos.relative(d));
            sources += is_source(f, n) && passes(ctx, s, d, n);
        }
        if (sources >= 3) spread_to_sides(ctx, f, pos, s);
        return;
    }
    if (is_source(f, s) || !is_hole(ctx, f, pos)) spread_to_sides(ctx, f, pos, s);
}

void tick_fluid(RuleContext& ctx, const Fluid& f, BlockPos pos, BlockState s) {
    auto current = s;
    if (!is_source(f, s)) {
        const auto next = new_liquid(ctx, f, pos);
        if (next.is_air()) {
            set_block(ctx, pos, next);
            return;
        }
        if (next != s) {
            set_block(ctx, pos, next); // schedules the next fluid tick (on_placed)
            current = next;
        }
    }
    spread(ctx, f, pos, current);
}
} // namespace

bool washed_away(BlockType t) noexcept {
    return t == BlockType::redstone_wire || t == BlockType::lever || t == BlockType::repeater || t == BlockType::comparator
        || t == BlockType::wheat || t == BlockType::redstone_torch || t == BlockType::redstone_wall_torch || t == BlockType::button;
}

// Entities' currents do not see the water of waterlogged blocks yet.
bool holds_water(BlockState s) { return holds(water, s) && !water_in_block(s); }

bool is_bubble_column(BlockState s) {
    return s.is(BlockType::other) && (s == bubbles().rising || s == bubbles().dragging);
}

bool bubble_drags(BlockState s) { return s == bubbles().dragging; }

bool is_bubble_base(BlockState s) {
    return s.is(BlockType::other) && (s == bubbles().sand || s == bubbles().magma);
}

// Newly placed bases check the water after 20 ticks. Existing columns
// react in 5 ticks, reading their support again when the check runs.
void bubble_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction side) {
    const auto above = pos.relative(Direction::up);
    if (is_bubble_base(s)) {
        if (side == Direction::up && ctx.block(above) == blocks::water_source())
            schedule(ctx, TickList::block, pos, s.type(), 20, 0);
        return;
    }
    schedule(ctx, TickList::fluid, pos, BlockType::water, 5, 0);
    const auto support = ctx.block(pos.relative(Direction::down));
    if (side == Direction::down || (!is_bubble_column(support) && !is_bubble_base(support)) ||
        (side == Direction::up && ctx.block(above) == blocks::water_source()))
        schedule(ctx, TickList::block, pos, s.type(), 5, 0);
}

void tick_bubble_column(RuleContext& ctx, BlockPos pos, BlockState s) {
    const bool base = is_bubble_base(s);
    const auto support = base ? s : ctx.block(pos.relative(Direction::down));
    const auto& b = bubbles();
    const auto next = is_bubble_column(support) ? support : support == b.sand ? b.rising :
                      support == b.magma ? b.dragging : blocks::water_source();
    // Update one contiguous stack in bottom-to-top order. A flowing
    // water block, a waterlogged block or a solid lid stops propagation.
    if (base) pos = pos.relative(Direction::up);
    for (; ctx.world().contains_y(pos.y); ++pos.y) {
        const auto here = ctx.block(pos);
        if (here != blocks::water_source() && !is_bubble_column(here)) break;
        set_block_quiet(ctx, pos, next);
    }
}

void tick_water(RuleContext& ctx, BlockPos pos, BlockState s) { tick_fluid(ctx, water_in(ctx), pos, s); }
void tick_lava(RuleContext& ctx, BlockPos pos, BlockState s) { tick_fluid(ctx, lava_in(ctx), pos, s); }

// Lava touching water above or beside it hardens, a source into obsidian and
// flowing lava into cobblestone; lava on soul soil beside blue ice becomes
// basalt. Else it moves on its next fluid tick (lava_water).
void lava_changed(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto& t = lava_states();
    const bool on_soul_soil = is_block(ctx.block(pos.relative(Direction::down)), t.soul_soil);
    for (const auto d : {Direction::up, Direction::north, Direction::south, Direction::west, Direction::east}) {
        const auto n = ctx.block(pos.relative(d));
        if (holds_water_fluid(n)) {
            set_block(ctx, pos, is_source(lava, s) ? blocks::obsidian() : t.cobblestone);
            return;
        }
        if (on_soul_soil && is_block(n, t.blue_ice)) {
            set_block(ctx, pos, t.basalt);
            return;
        }
    }
    schedule(ctx, TickList::fluid, pos, BlockType::other, lava_in(ctx).delay, 0);
}

} // namespace circuit::gameplay::detail

namespace circuit::gameplay {
bool waterlogged_block(BlockState s) { return detail::waterlogged(s); }
bool fluid_flows_into(BlockState s, bool lava) { return detail::holds(lava ? detail::lava : detail::water, s) && !detail::is_of(lava ? detail::lava : detail::water, s); }
bool is_lava(BlockState s) { return detail::lava_level(s) >= 0; }
bool is_lava_source(BlockState s) { return detail::lava_level(s) == 0; }
BlockState lava_source() { return detail::lava_state(0); }
float lava_height(BlockState s, BlockState above) {
    if (!is_lava(s)) return 0.0f;
    if (is_lava(above)) return 1.0f;
    const int level = detail::lava_level(s);
    const int amount = level <= 0 || level >= 8 ? 8 : 8 - level;
    return static_cast<float>(amount) / 9.0f;
}
} // namespace circuit::gameplay

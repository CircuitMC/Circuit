// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "growth.hpp"
#include <array>
#include <string>
#include <string_view>
#include <vector>

// Blocks that need support, as both official servers keep them (reports of
// what every state supports and of every state's survival,
// tests/fixtures/collision/support-*.txt and survival-*.txt; minecraft.wiki
// "Torch", "Lantern", "Ladder", "Carpet", "Flower" and "Sapling"):
// - torches and soul torches stand on a top whose middle bears them, wall
//   torches hang on the whole face behind them;
// - lanterns stand as torches do, or hang under a bottom whose middle holds
//   them;
// - ladders hang on the whole face behind them;
// - carpets lie on anything but air;
// - signs and banners stand on a solid block or hang on one behind them
//   (registry::solid), and break when it goes; a bed's halves need each
//   other, and only its head drops the bed;
// - flowers and saplings grow on soil (registry::soil); the lower half of a
//   tall flower (sunflower, lilac, rose bush, peony) too, and goes when the
//   block above is not its upper half, which stands on it;
// - other plants grow on the ground of their kind (tests/fixtures/collision/
//   plants-*.txt): grasses, ferns, bushes, petals, wildflowers and sweet
//   berry bushes on soil (tall grass and large ferns as tall flowers); dead
//   bushes and dry grasses also on sand and terracotta (on 1.21.4 not on
//   farmland); fungi, roots and nether sprouts also on nylium and soul soil;
//   wither roses also on netherrack, soul sand and soul soil; azaleas and
//   mangrove propagules (not hanging ones) also on clay; crops on farmland;
//   nether wart on soul sand; bamboo on soil but farmland, on sand, gravel and
//   bamboo;
// - sugar cane on sugar cane, or on soil but farmland or sand with water
//   beside that block; cacti on cacti or sand with nothing solid or lava
//   beside them and no liquid above (plant-contexts-*.txt); lily pads on
//   water sources or ice; sea pickles on a top their collision reaches;
// - vines on their own kind or a sturdy face (weeping and cave vines hang,
//   twisting vines stand), hanging roots under a sturdy face, spore blossoms
//   under a bottom whose middle holds them, pale hanging moss under itself,
//   leaves or either shape's whole bottom, hanging propagules under mangrove
//   leaves;
// - small dripleaves on clay or moss (waterlogged also on soil and clay), as
//   tall flowers; big dripleaves on soil and clay, stems or big dripleaves,
//   stems also under a stem or big dripleaf (dripleaf.cpp tilts them);
// - mushrooms on mycelium, podzol and nylium, or below light 13 on a block
//   that occludes light whole (the light as of the start of the tick).
// A shape update that finds one unsupported (torches, lanterns and ladders:
// from their support's side) breaks it with its drops, and a piston that
// sets one down where it cannot stay breaks it at once; sugar cane, cacti,
// vines, pale hanging moss and dripleaf stems break a tick later instead, in
// a block tick.
// Without data packs they drop themselves (their loot tables do the same),
// young crops and bamboo shoots what their loot tables give, and plants whose
// loot is random or needs shears (grasses, ferns, dead bushes, stems, vines,
// hanging roots, pale hanging moss) nothing.
namespace circuit::gameplay::detail {
namespace {
enum class Need : std::uint8_t {
    none, standing, wall, lantern, ladder, carpet, plant, tall_plant, standing_sign, wall_sign, bed, cane, cactus, lily_pad, sea_pickle,
    vine, hanging_roots, spore_blossom, hanging_moss, small_dripleaf, big_dripleaf, dripleaf_stem, mushroom, snow
};
// The ground a plant grows on: one bit each in a block's grounds.
enum class Ground : std::uint8_t {
    soil, dry, nether, wither, clay, farmland, soul_sand, bamboo, cane, cactus, small_dripleaf, big_dripleaf, mushroom
};
constexpr std::uint16_t bit(Ground g) { return static_cast<std::uint16_t>(1u << static_cast<unsigned>(g)); }

struct Kind {
    Need need = Need::none;
    Ground ground = Ground::soil;
};

const std::vector<Kind>& kinds() {
    static const std::vector<Kind> out = [] {
        constexpr std::array<std::string_view, 30> soil_plants{
            "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip",
            "pink_tulip", "oxeye_daisy", "cornflower", "lily_of_the_valley", "torchflower", "closed_eyeblossom", "open_eyeblossom",
            "oak_sapling", "spruce_sapling", "birch_sapling", "jungle_sapling", "acacia_sapling", "dark_oak_sapling",
            "cherry_sapling", "pale_oak_sapling", "fern", "short_grass", "bush", "firefly_bush", "pink_petals", "wildflowers",
            "sweet_berry_bush"};
        constexpr std::array<std::pair<std::string_view, Ground>, 21> other_plants{{
            {"dead_bush", Ground::dry}, {"short_dry_grass", Ground::dry}, {"tall_dry_grass", Ground::dry},
            {"crimson_fungus", Ground::nether}, {"warped_fungus", Ground::nether}, {"crimson_roots", Ground::nether},
            {"warped_roots", Ground::nether}, {"nether_sprouts", Ground::nether}, {"wither_rose", Ground::wither},
            {"azalea", Ground::clay}, {"flowering_azalea", Ground::clay}, {"mangrove_propagule", Ground::clay},
            {"carrots", Ground::farmland}, {"potatoes", Ground::farmland}, {"beetroots", Ground::farmland},
            {"melon_stem", Ground::farmland}, {"pumpkin_stem", Ground::farmland}, {"torchflower_crop", Ground::farmland},
            {"attached_melon_stem", Ground::farmland}, {"attached_pumpkin_stem", Ground::farmland},
            {"nether_wart", Ground::soul_sand}}};
        std::vector<Kind> v(registry::block_count());
        for (std::uint32_t b = 0; b < v.size(); ++b) {
            const auto name = registry::game_name(b);
            if (name == "torch" || name == "soul_torch") v[b].need = Need::standing;
            else if (name == "wall_torch" || name == "soul_wall_torch") v[b].need = Need::wall;
            else if (name == "lantern" || name == "soul_lantern") v[b].need = Need::lantern;
            else if (name == "ladder") v[b].need = Need::ladder;
            else if (name == "moss_carpet" || (name.ends_with("_carpet") && name != "pale_moss_carpet")) v[b].need = Need::carpet;
            else if (std::ranges::find(soil_plants, name) != soil_plants.end()) v[b].need = Need::plant;
            else if (const auto it = std::ranges::find(other_plants, name, &std::pair<std::string_view, Ground>::first); it != other_plants.end())
                v[b] = {Need::plant, it->second};
            else if (name == "bamboo_sapling" || name == "bamboo") v[b] = {Need::plant, Ground::bamboo};
            else if (name == "sugar_cane") v[b] = {Need::cane, Ground::cane};
            else if (name == "cactus") v[b] = {Need::cactus, Ground::cactus};
            else if (name == "lily_pad") v[b].need = Need::lily_pad;
            else if (name == "sea_pickle") v[b].need = Need::sea_pickle;
            else if (name == "weeping_vines" || name == "weeping_vines_plant" || name == "twisting_vines" || name == "twisting_vines_plant"
                     || name == "cave_vines" || name == "cave_vines_plant" || name == "kelp" || name == "kelp_plant")
                v[b].need = Need::vine;
            else if (name == "hanging_roots") v[b].need = Need::hanging_roots;
            else if (name == "spore_blossom") v[b].need = Need::spore_blossom;
            else if (name == "pale_hanging_moss") v[b].need = Need::hanging_moss;
            else if (name == "small_dripleaf") v[b] = {Need::small_dripleaf, Ground::small_dripleaf};
            else if (name == "big_dripleaf") v[b] = {Need::big_dripleaf, Ground::big_dripleaf};
            else if (name == "big_dripleaf_stem") v[b] = {Need::dripleaf_stem, Ground::big_dripleaf};
            else if (name == "brown_mushroom" || name == "red_mushroom") v[b] = {Need::mushroom, Ground::mushroom};
            else if (name == "snow") v[b].need = Need::snow;
            else if (name == "sunflower" || name == "lilac" || name == "rose_bush" || name == "peony" || name == "tall_grass"
                     || name == "large_fern")
                v[b].need = Need::tall_plant;
            else if ((name.ends_with("_wall_sign") && !name.ends_with("_hanging_sign")) || name.ends_with("_wall_banner")) v[b].need = Need::wall_sign;
            else if ((name.ends_with("_sign") && !name.ends_with("_hanging_sign")) || name.ends_with("_banner")) v[b].need = Need::standing_sign;
            else if (name.ends_with("_bed")) v[b].need = Need::bed;
        }
        return v;
    }();
    return out;
}

// The grounds each block is (plants of those kinds grow on it).
const std::vector<std::uint16_t>& grounds() {
    static const std::vector<std::uint16_t> out = [] {
        std::vector<std::uint16_t> v(registry::block_count());
        for (std::uint32_t b = 0; b < v.size(); ++b) {
            const auto name = registry::game_name(b);
            const bool soil = name == "dirt" || name == "coarse_dirt" || name == "grass_block" || name == "podzol" || name == "mycelium"
                           || name == "rooted_dirt" || name == "moss_block" || name == "pale_moss_block" || name == "mud"
                           || name == "muddy_mangrove_roots" || name == "farmland";
            const bool sand = name == "sand" || name == "red_sand" || name == "suspicious_sand";
            const bool terracotta = name == "terracotta" || (name.ends_with("_terracotta") && !name.ends_with("glazed_terracotta"));
            std::uint16_t g = 0;
            if (soil) g |= bit(Ground::soil) | bit(Ground::dry) | bit(Ground::nether) | bit(Ground::wither) | bit(Ground::clay);
            if (soil && name != "farmland") g |= bit(Ground::bamboo);
            if (sand || terracotta) g |= bit(Ground::dry);
            if (sand || name == "gravel" || name == "suspicious_gravel" || name == "bamboo" || name == "bamboo_sapling") g |= bit(Ground::bamboo);
            if (name == "crimson_nylium" || name == "warped_nylium" || name == "soul_soil") g |= bit(Ground::nether);
            if (name == "netherrack" || name == "soul_sand" || name == "soul_soil") g |= bit(Ground::wither);
            if (name == "clay") g |= bit(Ground::clay);
            if (name == "farmland") g |= bit(Ground::farmland);
            if (name == "soul_sand") g |= bit(Ground::soul_sand);
            // Sugar cane: soil but farmland, and sand (and itself, by its rule);
            // cacti: sand (and themselves).
            if ((soil && name != "farmland") || sand || name == "sugar_cane") g |= bit(Ground::cane);
            if (sand || name == "cactus") g |= bit(Ground::cactus);
            // Small dripleaves: clay and moss (in water also on soil); big
            // dripleaves: soil and clay, and their stems and heads.
            if (name == "clay" || name == "moss_block") g |= bit(Ground::small_dripleaf);
            if (soil || name == "clay" || name == "big_dripleaf" || name == "big_dripleaf_stem") g |= bit(Ground::big_dripleaf);
            // Mushrooms grow on these at any light.
            if (name == "mycelium" || name == "podzol" || name == "crimson_nylium" || name == "warped_nylium") g |= bit(Ground::mushroom);
            v[b] = g;
        }
        return v;
    }();
    return out;
}

Kind kind_of(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto block = registry::block_of(s.registry_state());
    return block ? kinds()[*block] : Kind{};
}
Need need_of(BlockState s) { return kind_of(s).need; }

// Whether a plant of the ground `g` grows on `below` in `release`.
bool grows_on(Ground g, BlockState below, std::string_view release) {
    if (!below.is(BlockType::other)) return false;
    const auto block = registry::block_of(below.registry_state());
    if (!block || (grounds()[*block] & bit(g)) == 0) return false;
    // Dead bushes and dry grass grow on farmland from 1.21.5; big dripleaves
    // on pale moss until then.
    if (g == Ground::dry && release == "1.21.4" && registry::game_name(*block) == "farmland") return false;
    return !(g == Ground::big_dripleaf && release != "1.21.4" && registry::game_name(*block) == "pale_moss_block");
}

std::string value_of(BlockState s, std::string_view key) {
    for (const auto& [k, v] : registry::properties(s.registry_state()))
        if (k == key) return v;
    return {};
}

Direction facing_of(BlockState s) {
    const auto f = value_of(s, "facing");
    return f == "north" ? Direction::north : f == "south" ? Direction::south : f == "west" ? Direction::west : Direction::east;
}

// The other half of a tall flower: the same block's other half beside it.
bool other_half_of(BlockState s, BlockState other, bool upper) {
    return other.is(BlockType::other) && registry::block_of(other.registry_state()) == registry::block_of(s.registry_state())
        && (value_of(other, "half") == "upper") == upper;
}

bool solid_block(BlockState s) {
    const auto state = physics::registry_state_of(s);
    return state && registry::solid(*state);
}

bool named(BlockState s, std::string_view name) {
    const auto block = s.is(BlockType::other) ? registry::block_of(s.registry_state()) : std::nullopt;
    return block && registry::game_name(*block) == name;
}
bool leaves(BlockState s) {
    const auto block = s.is(BlockType::other) ? registry::block_of(s.registry_state()) : std::nullopt;
    return block && registry::game_name(*block).ends_with("_leaves");
}
// Water or frosted ice, beside sugar cane's ground: any water, a waterlogged
// block's among them.
bool waters_cane(BlockState s) {
    const auto fluid = fluid_state(s);
    return (fluid && (fluid->first == "water" || fluid->first == "flowing_water")) || named(s, "frosted_ice");
}
// Water, lava and bubble columns (not waterlogged blocks).
bool liquid(BlockState s) { return s.is(BlockType::water) || is_lava(s) || named(s, "bubble_column"); }
// Whether the state's collision shape reaches the top of its cell.
bool top_reached(BlockState s, std::string_view release) {
    return std::ranges::any_of(physics::collision_boxes(s, release), [](const registry::Box& b) {
        return b.min_y < 1.0 && b.max_y >= 1.0 && b.max_x > b.min_x && b.max_z > b.min_z;
    });
}

// Whether the state's shape occludes light on all six faces (a full
// occluding block, as mushrooms need below them in the dark).
bool occludes_whole(std::uint32_t state) {
    if (registry::light_dampening(state) != 15) return false;
    const auto shape = registry::light_shape(state);
    // A block that blocks light whole, but tinted glass, which is see-through.
    if (shape == 0) return registry::game_name(*registry::block_of(state)) != "tinted_glass";
    return std::ranges::all_of(contracts::all_directions, [&](Direction d) {
        return std::ranges::all_of(registry::light_face(shape, d), [](std::uint64_t bits) { return bits == ~std::uint64_t{0}; });
    });
}

// Weeping, twisting and cave vines: a head and its body, the way they grow.
struct Vine {
    std::string_view head, body;
    Direction growth;
};
constexpr std::array<Vine, 4> vines{{{"weeping_vines", "weeping_vines_plant", Direction::down},
                                     {"twisting_vines", "twisting_vines_plant", Direction::up},
                                     {"cave_vines", "cave_vines_plant", Direction::down},
                                     {"kelp", "kelp_plant", Direction::up}}};
const Vine* vine_of(BlockState s) {
    for (const auto& v : vines)
        if (named(s, v.head) || named(s, v.body)) return &v;
    return nullptr;
}
bool of_vine(BlockState s, const Vine& v) { return named(s, v.head) || named(s, v.body); }

// Toward a bed's other half: its head is ahead of its foot.
Direction toward_other_half(BlockState bed) {
    return value_of(bed, "part") == "foot" ? facing_of(bed) : contracts::opposite(facing_of(bed));
}

bool middle(BlockState s, Direction face, std::string_view release) {
    const auto state = physics::registry_state_of(s);
    return state && registry::supports_middle(*state, face, release);
}
bool sturdy(BlockState s, Direction face, std::string_view release) {
    const auto state = physics::registry_state_of(s);
    return state && registry::sturdy_face(*state, face, release);
}
} // namespace

bool needs_support(BlockState s) { return need_of(s) != Need::none; }

bool supported(BlockState s, const Near& near, std::string_view release, const std::function<std::uint8_t()>& light) {
    const auto around = [&](Direction d) { return near(BlockPos{}.relative(d)); };
    switch (need_of(s)) {
    case Need::standing: return middle(around(Direction::down), Direction::up, release);
    case Need::lantern:
        return value_of(s, "hanging") == "true" ? middle(around(Direction::up), Direction::down, release)
                                                : middle(around(Direction::down), Direction::up, release);
    case Need::wall: case Need::ladder: {
        // A wall torch or ladder facing north hangs on the north face of the
        // block south of it.
        const auto facing = facing_of(s);
        return sturdy(around(contracts::opposite(facing)), facing, release);
    }
    case Need::carpet: return !around(Direction::down).is_air();
    case Need::plant: {
        // A hanging mangrove propagule hangs under mangrove leaves.
        if (value_of(s, "hanging") == "true") return named(around(Direction::up), "mangrove_leaves");
        return grows_on(kind_of(s).ground, around(Direction::down), release);
    }
    // Signs and banners stand on a solid block or hang on one behind them.
    case Need::standing_sign: return solid_block(around(Direction::down));
    case Need::wall_sign: return solid_block(around(contracts::opposite(facing_of(s))));
    // A bed half needs its other half.
    case Need::bed: {
        const auto other = around(toward_other_half(s));
        return other.is(BlockType::other) && registry::block_of(other.registry_state()) == registry::block_of(s.registry_state())
            && value_of(other, "part") != value_of(s, "part");
    }
    // A tall flower's lower half grows on soil, its upper half on its lower half.
    case Need::tall_plant: {
        if (value_of(s, "half") == "upper") return other_half_of(s, around(Direction::down), false);
        const auto below = physics::registry_state_of(around(Direction::down));
        return below && registry::soil(*below);
    }
    // Sugar cane stands on sugar cane, or on its ground with water (or
    // frosted ice) beside the ground.
    case Need::cane: {
        const auto below = around(Direction::down);
        if (same_block(below, s)) return true;
        if (!grows_on(Ground::cane, below, release)) return false;
        return std::ranges::any_of(contracts::horizontal_directions, [&](Direction d) {
            return waters_cane(near(BlockPos{0, -1, 0}.relative(d)));
        });
    }
    // A cactus stands on a cactus or sand, with nothing solid or lava beside
    // it and no liquid above it.
    case Need::cactus:
        for (const auto d : contracts::horizontal_directions) {
            const auto side = around(d);
            if (solid_block(side) || is_lava(side)) return false;
        }
        return !liquid(around(Direction::up)) && grows_on(Ground::cactus, around(Direction::down), release);
    // A lily pad lies on a water source or ice.
    case Need::lily_pad: {
        const auto below = around(Direction::down);
        const auto fluid = fluid_state(below);
        return (fluid && fluid->first == "water") || named(below, "ice") || named(below, "frosted_ice");
    }
    // Vines hang (or stand) on their own kind or a sturdy face; kelp
    // stands on kelp or a sturdy top but magma's (minecraft.wiki "Kelp").
    case Need::vine: {
        const auto& v = *vine_of(s);
        const auto attached = around(contracts::opposite(v.growth));
        if (v.head == "kelp" && named(attached, "magma_block")) return false;
        return of_vine(attached, v) || sturdy(attached, v.growth, release);
    }
    // Hanging roots hang under a sturdy face, spore blossoms under a bottom
    // whose middle holds them, pale hanging moss under itself, leaves and a
    // whole bottom face of the support or collision shape.
    case Need::hanging_roots: return sturdy(around(Direction::up), Direction::down, release);
    case Need::spore_blossom: return middle(around(Direction::up), Direction::down, release);
    case Need::hanging_moss: {
        const auto above = around(Direction::up);
        // Either shape's whole bottom: chorus flowers' collision, one layer of
        // snow's support shape.
        const auto state = physics::registry_state_of(above);
        return same_block(above, s) || leaves(above) || sturdy(above, Direction::down, release)
            || (state && registry::face_covered(*state, Direction::down));
    }
    // A small dripleaf's lower half grows on clay or moss, or in water on
    // soil and clay; its upper half on its lower half (dripleaves).
    case Need::small_dripleaf: {
        if (value_of(s, "half") == "upper") return other_half_of(s, around(Direction::down), false);
        const auto below = around(Direction::down);
        if (grows_on(Ground::small_dripleaf, below, release)) return true;
        const auto state = physics::registry_state_of(below);
        return value_of(s, "waterlogged") == "true" && (named(below, "clay") || (state && registry::soil(*state)));
    }
    // A big dripleaf stands on its ground, a stem or a big dripleaf; a stem
    // also needs a stem or a big dripleaf above it.
    case Need::big_dripleaf: return grows_on(Ground::big_dripleaf, around(Direction::down), release);
    case Need::dripleaf_stem: {
        const auto above = around(Direction::up);
        return grows_on(Ground::big_dripleaf, around(Direction::down), release) && !named(around(Direction::down), "big_dripleaf")
            && (named(above, "big_dripleaf") || named(above, "big_dripleaf_stem"));
    }
    // Mushrooms grow on their ground at any light, on a block whose shape
    // occludes light whole below light 13.
    case Need::mushroom: {
        const auto below = around(Direction::down);
        if (grows_on(Ground::mushroom, below, release)) return true;
        const auto state = physics::registry_state_of(below);
        return (light ? light() : 15) < 13 && state && occludes_whole(*state);
    }
    // A sea pickle sits on a top its collision shape reaches, or a sturdy one.
    case Need::sea_pickle: return top_reached(around(Direction::down), release) || sturdy(around(Direction::down), Direction::up, release);
    // A snow layer lies on a whole top face of a collision shape (eight layers
    // of snow among them), honey, soul sand or mud, but not on ice, packed
    // ice or a barrier (tests/fixtures/collision/snow-*.txt).
    case Need::snow: {
        const auto state = physics::registry_state_of(around(Direction::down));
        if (!state) return false;
        const auto below = registry::game_name(*registry::block_of(*state));
        if (below == "ice" || below == "packed_ice" || below == "barrier") return false;
        if (below == "honey_block" || below == "soul_sand" || below == "mud") return true;
        if (below == "snow") return value_of(around(Direction::down), "layers") == "8";
        return registry::face_covered(*state, Direction::up);
    }
    default: return true;
    }
}

bool supported_at(RuleContext& ctx, BlockPos pos, BlockState s) {
    return supported(s, [&](BlockPos o) { return bearing(ctx, {pos.x + o.x, pos.y + o.y, pos.z + o.z}); }, ctx.bundle().schema.content_release,
                     [&] { return ctx.light(pos); });
}

bool checks_later(BlockState s) {
    const auto n = need_of(s);
    return n == Need::cane || n == Need::cactus || n == Need::vine || n == Need::hanging_moss || n == Need::dripleaf_stem;
}

void check_support_later(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (checks_later(s) && !supported_at(ctx, pos, s)) schedule(ctx, TickList::block, pos, BlockType::other, 1, 0);
}

void support_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (checks_later(s) && !supported_at(ctx, pos, s)) destroy_block(ctx, pos);
}

void support_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d) {
    // Vines look again a tick after an update from the side they hang on;
    // on the side they grow to, a body without its kind there becomes a head
    // of a random age (a level-random draw) and a head with it a body, cave
    // vines keeping their berries (vines).
    if (const auto* v = vine_of(s)) {
        if (d == contracts::opposite(v->growth)) check_support_later(ctx, pos, s);
        if (d != v->growth) return;
        const bool head = named(s, v->head);
        if (head == of_vine(ctx.block(pos.relative(d)), *v)) {
            const auto to = registry::find_block(ctx.bundle().schema.content_release, head ? v->body : v->head);
            auto props = registry::properties(registry::block(*to).default_state);
            for (auto& [key, value] : props) {
                if (key == "berries") value = value_of(s, "berries");
                if (key == "age") value = std::to_string(ctx.random_int(25));
            }
            set_block_quiet(ctx, pos, BlockState::registered(registry::state_of(*to, props).value()));
        }
        return;
    }
    // Pale hanging moss is the tip when no moss hangs under it.
    if (need_of(s) == Need::hanging_moss) {
        // vine_hosts_more: moss that hangs on nothing goes after any update.
        if (d == Direction::up || growth::live(ctx)) check_support_later(ctx, pos, s);
        if (d == Direction::down) {
            const auto tip = same_block(ctx.block(pos.relative(d)), s) ? "false" : "true";
            if (value_of(s, "tip") != tip) {
                auto props = registry::properties(s.registry_state());
                for (auto& [key, value] : props)
                    if (key == "tip") value = tip;
                set_block_quiet(ctx, pos, BlockState::registered(registry::state_of(*registry::block_of(s.registry_state()), props).value()));
            }
        }
        return;
    }
    // A big dripleaf's stem looks again a tick after an update from above or
    // below; a big dripleaf at once after one from below, and becomes a stem
    // when a big dripleaf is set on it (dripleaves).
    if (need_of(s) == Need::dripleaf_stem) {
        if (d == Direction::up || d == Direction::down) check_support_later(ctx, pos, s);
        return;
    }
    if (need_of(s) == Need::big_dripleaf) {
        if (d == Direction::up && named(ctx.block(pos.relative(d)), "big_dripleaf")) {
            const auto stem = registry::find_block(ctx.bundle().schema.content_release, "big_dripleaf_stem");
            const std::vector<registry::Property> props{{"facing", value_of(s, "facing")}, {"waterlogged", value_of(s, "waterlogged")}};
            set_block_quiet(ctx, pos, BlockState::registered(registry::state_of(*stem, props).value()));
        } else if (d == Direction::down && !supported_at(ctx, pos, s)) {
            destroy_block(ctx, pos);
        }
        return;
    }
    if (growth::live(ctx) && growth::bamboo_stalk(s)) {
        if (!supported_at(ctx, pos, s)) schedule(ctx, TickList::block, pos, BlockType::other, 1, 0);
        return;
    }
    // Sugar cane and cacti look again a tick after any update.
    if (checks_later(s)) {
        check_support_later(ctx, pos, s);
        return;
    }
    // Torches, lanterns and ladders look again only when their support's side
    // changes, carpets, flowers and saplings on any update.
    std::optional<Direction> side;
    switch (need_of(s)) {
    case Need::standing: side = Direction::down; break;
    case Need::lantern: side = value_of(s, "hanging") == "true" ? Direction::up : Direction::down; break;
    case Need::wall: case Need::ladder: case Need::wall_sign: side = contracts::opposite(facing_of(s)); break;
    case Need::standing_sign: side = Direction::down; break;
    case Need::bed: side = toward_other_half(s); break;
    case Need::spore_blossom: case Need::hanging_roots:
        if (growth::live(ctx)) side = Direction::up; // vine_hosts
        break;
    default: break;
    }
    if (side && *side != d) return;
    // A tall flower's (or small dripleaf's) lower half also goes when the block
    // above is not its upper half.
    const bool lost_top = (need_of(s) == Need::tall_plant || need_of(s) == Need::small_dripleaf) && d == Direction::up
                       && value_of(s, "half") == "lower" && !other_half_of(s, ctx.block(pos.relative(Direction::up)), true);
    if (lost_top || !supported_at(ctx, pos, s) || detail::growth::too_dark(ctx, pos, s)) destroy_block(ctx, pos);
}

bool tall_plant(BlockState s) { return need_of(s) == Need::tall_plant; }

std::optional<BlockPos> partner_half(BlockPos pos, BlockState s) {
    if (s.is(BlockType::door)) return pos.relative(s.level() & 1 ? Direction::down : Direction::up);
    if (!s.is(BlockType::other)) return std::nullopt;
    if (const auto part = value_of(s, "part"); part == "foot" || part == "head") {
        const auto f = value_of(s, "facing");
        const auto way = f == "north" ? Direction::north : f == "south" ? Direction::south : f == "west" ? Direction::west : Direction::east;
        return pos.relative(part == "foot" ? way : contracts::opposite(way));
    }
    const auto half = value_of(s, "half");
    if (half == "lower" || half == "upper") return pos.relative(half == "lower" ? Direction::up : Direction::down);
    return std::nullopt;
}

std::optional<ItemStack> supported_drop(BlockState s) {
    if (need_of(s) == Need::none) return std::nullopt;
    // A tall flower drops from its lower half, a bed from its head.
    if (need_of(s) == Need::tall_plant && value_of(s, "half") == "upper") return std::nullopt;
    // A small dripleaf drops only for shears; a stem drops its big dripleaf.
    if (need_of(s) == Need::small_dripleaf) return std::nullopt;
    if (need_of(s) == Need::dripleaf_stem) return ItemStack{*items::by_name("minecraft:big_dripleaf"), 1};
    if (need_of(s) == Need::bed && value_of(s, "part") == "foot") return std::nullopt;
    // A wall torch, sign or banner drops the item of the standing one; young
    // crops and a bamboo shoot drop what their loot tables give them.
    auto name = std::string("minecraft:") + std::string(registry::game_name(*registry::block_of(s.registry_state())));
    if (const auto wall = name.find("wall_"); wall != std::string::npos) name.erase(wall, 5);
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 5> crops{{{"minecraft:carrots", "minecraft:carrot"},
        {"minecraft:potatoes", "minecraft:potato"}, {"minecraft:beetroots", "minecraft:beetroot_seeds"},
        {"minecraft:torchflower_crop", "minecraft:torchflower_seeds"}, {"minecraft:bamboo_sapling", "minecraft:bamboo"}}};
    if (const auto it = std::ranges::find(crops, name, &std::pair<std::string_view, std::string_view>::first); it != crops.end()) {
        // Ripe ones drop more, which the rules do not give without data packs.
        if (value_of(s, "age") != "0" && name != "minecraft:bamboo_sapling") return std::nullopt;
        name = it->second;
    }
    // Grasses, ferns, bushes and sprouts drop nothing without shears (but a
    // seed or stick a random roll may give), nor do stems and berry bushes
    // without random rolls; petals drop one for each flower.
    // Vines too (a random roll), hanging roots and pale hanging moss (only
    // shears); cave vines drop their berries.
    // Snow layers drop snowballs only by their loot table.
    static constexpr std::array<std::string_view, 21> nothing{"minecraft:snow", "minecraft:attached_melon_stem", "minecraft:attached_pumpkin_stem",
        "minecraft:fern", "minecraft:tall_grass", "minecraft:large_fern", "minecraft:short_grass", "minecraft:dead_bush", "minecraft:bush",
        "minecraft:short_dry_grass", "minecraft:tall_dry_grass", "minecraft:nether_sprouts", "minecraft:melon_stem", "minecraft:pumpkin_stem",
        "minecraft:sweet_berry_bush", "minecraft:weeping_vines", "minecraft:weeping_vines_plant", "minecraft:twisting_vines",
        "minecraft:twisting_vines_plant", "minecraft:hanging_roots", "minecraft:pale_hanging_moss"};
    if (std::ranges::find(nothing, name) != nothing.end()) return std::nullopt;
    if (name == "minecraft:kelp_plant") name = "minecraft:kelp";
    if (name == "minecraft:cave_vines" || name == "minecraft:cave_vines_plant") {
        if (value_of(s, "berries") != "true") return std::nullopt;
        name = "minecraft:glow_berries";
    }
    if (name == "minecraft:pink_petals" || name == "minecraft:wildflowers" || name == "minecraft:sea_pickle") {
        const auto item = items::by_name(name);
        const auto count = std::stoi(value_of(s, name == "minecraft:sea_pickle" ? "pickles" : "flower_amount"));
        return item ? std::optional(ItemStack{*item, static_cast<std::uint8_t>(count)}) : std::nullopt;
    }
    const auto item = items::by_name(name);
    return item ? std::optional(ItemStack{*item, 1}) : std::nullopt;
}

} // namespace circuit::gameplay::detail

namespace circuit::gameplay {
bool block_supported(BlockState s, const std::function<BlockState(contracts::Direction)>& around, std::string_view release) {
    return detail::supported(
        s,
        [&](contracts::BlockPos o) {
            for (const auto d : contracts::all_directions)
                if (contracts::BlockPos{}.relative(d) == o) return around(d);
            return blocks::air();
        },
        release);
}
bool block_ticks_scheduled(BlockState s) {
    return brushable(s) || detail::lightning_rod(s) || detail::falls(s) || detail::growth::ticks(s) || detail::growth::dragon_egg(s) || detail::checks_later(s) || detail::is_big_dripleaf(s) || detail::is_farmland(s) || detail::is_fire(s)
        || detail::nests::pending(s) || detail::is_dried_ghast(s) || detail::is_frosted_ice(s) || detail::is_leaves(s) || detail::is_bubble_column(s) || detail::is_bubble_base(s);
}
bool block_supported_near(BlockState s, const std::function<BlockState(contracts::BlockPos offset)>& near, std::string_view release,
                          std::uint8_t light) {
    if (detail::is_fire(s) || detail::is_soul_fire(s)) return detail::fire_supported(s, near, release);
    return detail::supported(s, near, release, [light] { return light; });
}
} // namespace circuit::gameplay

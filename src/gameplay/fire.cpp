// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include "internal.hpp"
#include "precipitation.hpp"
#include "sensor.hpp"
#include "splash_contact.hpp"
#include <circuit/gameplay/item_resistance.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>

// Fire (both official servers; fire_basics, fire_stone, fire_netherrack,
// fire_planks, fire_log, fire_tnt, fire_wool; which blocks burn,
// tests/fixtures/collision/fire-*.txt; the odds, minecraft.wiki "Fire"):
// - fire stays on a block whose top is sturdy or beside a flammable block,
//   soul fire on soul sand and soul soil; an update that finds it without
//   that removes it. Fire takes the faces (north, east, south, west, up) of
//   its flammable neighbors when the block below neither bears nor feeds it;
// - every state set for fire, its own changes of age included, draws the
//   delay of its block tick, 30 + nextInt(10), from the level random (a tick
//   already scheduled is kept); fire set where it cannot stay is removed
//   after that draw;
// - in its block tick it draws the next delay, and then, with doFireTick
//   (and from 1.21.5 a player near the chunk, as for random ticks, or
//   allowFireTicksAwayFromPlayer): unsupported, it goes; it ages by
//   nextInt(3) / 2; unless the block below is netherrack or magma, without a
//   flammable neighbor it goes out when the block below is not sturdy or it
//   was older than 3, and at age 15 it goes out one time in four with nothing
//   flammable below; then, by its age before the tick, it tries to burn its
//   six neighbors (east, west, down, up, north, south: nextInt(300, or 250
//   up and down) below their burn odds; then fire takes their place one
//   time in (age + 10) / 5, of its age + nextInt(5) / 4, else they are
//   removed; TNT burned is primed) and to spread to the empty cells from one
//   below to four above it beside flammable blocks: x, then z, then y, with
//   nextInt(100, 100 more for each level above the next) at most (their best
//   ignite odds + 40 + 7 * difficulty) / (age + 30). In a humid biome the
//   bounds of the neighbors are 50 less, and the chance to spread is halved
//   (fire_*_humid; minecraft.wiki "Fire").
// Entities in fire and lava (both official servers; items_in_fire,
// entities_in_lava): an item whose box reaches a fire's cell after a move
// takes the fire's damage (fire 1, soul fire 2) and burns for at least 160
// ticks; one in lava takes 4 and burns for at least 300 (LavaContact: after
// its move from 1.21.5, at the start of its ticks but its first before). A
// burning item takes 1 at the start of each tick its fire ticks are a
// multiple of 20, out of lava, and they count down. Netherite and ancient
// debris do neither. Arrows in fire or lava burn as long; a flying arrow's
// fire counts down after that, a stuck one's does not count.
// Rain reaches a fire at its own cell or one of four horizontal
// neighbors. The extinction chance grows from 20% to 65% with age
// (Minecraft Wiki, Fire). Permanent fire retains its supporting block.
namespace circuit::gameplay::detail {
namespace {
struct Odds {
    std::uint8_t ignite = 0, burn = 0;
};

// The ignite and burn odds of a block by its name.
Odds odds_of(std::string_view n) {
    const auto ends = [&](std::string_view suffix) { return n.ends_with(suffix); };
    if (n.starts_with("crimson") || n.starts_with("warped") || n.starts_with("stripped_crimson") || n.starts_with("stripped_warped")
        || n == "nether_brick_fence" || n == "petrified_oak_slab")
        return {};
    if (ends("_log") || ends("_wood") || n == "bamboo_block" || n == "stripped_bamboo_block" || n == "coal_block") return {5, 5};
    if (ends("_planks") || ends("_slab") || ends("_stairs") || ends("_fence") || ends("_fence_gate")) {
        static constexpr std::array<std::string_view, 11> woods{"oak", "spruce", "birch", "jungle", "acacia", "dark_oak",
                                                                "mangrove", "cherry", "pale_oak", "bamboo", "bamboo_mosaic"};
        for (const auto w : woods)
            for (const auto kind : {"_planks", "_slab", "_stairs", "_fence", "_fence_gate"})
                if (n == std::string(w) + kind) return {5, 20};
        return {};
    }
    if (n == "bamboo_mosaic" || n == "composter" || n == "beehive" || n == "mangrove_roots") return {5, 20};
    if (n == "pale_moss_block" || n == "pale_moss_carpet" || n == "pale_hanging_moss") return {5, 100};
    if (n == "cave_vines" || n == "cave_vines_plant") return {15, 60};
    if (n == "tnt" || n == "vine" || n == "glow_lichen") return {15, 100};
    if (n == "target") return {15, 20};
    if (n == "bookshelf" || n == "lectern" || n == "bee_nest") return {30, 20};
    if (ends("_leaves") || ends("_wool") || n == "hanging_roots" || n == "azalea" || n == "flowering_azalea" || n == "dried_kelp_block")
        return {30, 60};
    if ((ends("_carpet") && n != "moss_carpet") || n == "hay_block") return {60, 20};
    if (n == "bamboo" || n == "scaffolding") return {60, 60};
    static constexpr std::array<std::string_view, 39> plants{
        "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip",
        "oxeye_daisy", "cornflower", "lily_of_the_valley", "wither_rose", "torchflower", "open_eyeblossom", "closed_eyeblossom",
        "sweet_berry_bush", "sunflower", "lilac", "rose_bush", "peony", "short_grass", "tall_grass", "fern", "large_fern",
        "short_dry_grass", "tall_dry_grass", "dead_bush", "pitcher_plant", "cactus_flower", "firefly_bush", "bush", "big_dripleaf",
        "big_dripleaf_stem", "small_dripleaf", "spore_blossom", "pink_petals", "wildflowers", "leaf_litter"};
    if (std::ranges::find(plants, n) != plants.end()) return {60, 100};
    return {};
}

const std::vector<Odds>& block_odds() {
    static const std::vector<Odds> out = [] {
        std::vector<Odds> v(registry::block_count());
        for (std::uint32_t b = 0; b < v.size(); ++b) v[b] = odds_of(registry::game_name(b));
        return v;
    }();
    return out;
}

std::optional<std::uint32_t> block_named(BlockState s) {
    const auto state = physics::registry_state_of(s);
    return state ? registry::block_of(*state) : std::nullopt;
}

std::string_view name_of(BlockState s) {
    const auto block = block_named(s);
    return block ? registry::game_name(*block) : std::string_view{};
}

// A waterlogged block does not burn.
Odds odds(BlockState s) {
    const auto state = physics::registry_state_of(s);
    const auto block = state ? registry::block_of(*state) : std::nullopt;
    if (!block || block_odds()[*block].ignite == 0) return {};
    for (const auto& [k, v] : registry::properties(*state))
        if (k == "waterlogged" && v == "true") return {};
    return block_odds()[*block];
}

bool flammable(BlockState s) { return odds(s).ignite > 0; }

bool sturdy_top(BlockState s, std::string_view release) {
    const auto state = physics::registry_state_of(s);
    return state && registry::sturdy_face(*state, Direction::up, release);
}

bool infiniburn(BlockState s) {
    const auto n = name_of(s);
    return n == "netherrack" || n == "magma_block";
}

bool flammable_beside(RuleContext& ctx, BlockPos pos) {
    return std::ranges::any_of(contracts::all_directions, [&](Direction d) { return flammable(ctx.block(pos.relative(d))); });
}

int age_of(BlockState s) {
    for (const auto& [k, v] : registry::properties(s.registry_state()))
        if (k == "age") return std::stoi(v);
    return 0;
}

// Fire of an age at a cell: with the faces of its flammable neighbors when
// the block below neither bears nor feeds it.
BlockState fire_of_age(RuleContext& ctx, BlockPos pos, int age) {
    const auto release = ctx.bundle().schema.content_release;
    const auto below = ctx.block(pos.relative(Direction::down));
    const bool hanging = !flammable(below) && !sturdy_top(below, release);
    const auto face = [&](Direction d) -> std::string { return hanging && flammable(ctx.block(pos.relative(d))) ? "true" : "false"; };
    const std::vector<registry::Property> props{{"age", std::to_string(age)}, {"east", face(Direction::east)},
                                                {"north", face(Direction::north)}, {"south", face(Direction::south)},
                                                {"up", face(Direction::up)}, {"west", face(Direction::west)}};
    return BlockState::registered(registry::state_of(*registry::find_block(release, "fire"), props).value());
}

void schedule_fire(RuleContext& ctx, BlockPos pos) {
    const auto delay = static_cast<std::uint32_t>(30 + ctx.random_int(10));
    schedule(ctx, TickList::block, pos, BlockType::other, delay, 0);
}

bool stays(RuleContext& ctx, BlockPos pos, BlockState s) {
    return fire_supported(s, [&](BlockPos o) { return ctx.block({pos.x + o.x, pos.y + o.y, pos.z + o.z}); },
                          ctx.bundle().schema.content_release);
}

// A neighbor burning: fire takes its place or it is gone; TNT is primed.
bool near_rain(RuleContext& ctx, BlockPos pos) {
    if (!ctx.sky().raining || ctx.dimension() != contracts::DimensionId::overworld) return false;
    return climate::rain_at(ctx, pos) || std::ranges::any_of(contracts::horizontal_directions,
        [&](Direction d) { return climate::rain_at(ctx, pos.relative(d)); });
}

// What a fire that spreads leaves in a cell: soul fire above soul sand and
// soul soil, as a player's fire is there.
BlockState spread_fire(RuleContext& ctx, BlockPos pos, int age) {
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        const auto below = name_of(ctx.block(pos.relative(Direction::down)));
        if (below == "soul_sand" || below == "soul_soil")
            return BlockState::registered(registry::block(*registry::find_block(ctx.bundle().schema.content_release, "soul_fire")).default_state);
    }
    return fire_of_age(ctx, pos, age);
}

void burn(RuleContext& ctx, BlockPos pos, int chance, int age) {
    const auto s = ctx.block(pos);
    if (ctx.random_int(chance) >= odds(s).burn) return;
    if (ctx.random_int(age + 10) < 5 && !climate::rain_at(ctx, pos))
        set_block(ctx, pos, spread_fire(ctx, pos, std::min(age + ctx.random_int(5) / 4, 15)));
    else set_block(ctx, pos, blocks::air());
    if (is_tnt(s)) prime_burned(ctx, pos);
}

std::string value_of(BlockState s, std::string_view key) {
    for (const auto& [k, v] : registry::properties(s.registry_state()))
        if (k == key) return v;
    return {};
}

// A campfire, candles or a candle cake that flint and steel or a fire charge
// lights: unlit, and not in water.
bool lightable(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto n = name_of(s);
    const bool campfire = n == "campfire" || n == "soul_campfire";
    const bool candle = n.ends_with("candle");
    if (!campfire && !candle && !n.ends_with("candle_cake")) return false;
    return value_of(s, "lit") == "false" && value_of(s, "waterlogged") != "true";
}

BlockState lit(BlockState s, bool on = true) {
    auto props = registry::properties(s.registry_state());
    for (auto& [k, v] : props)
        if (k == "lit") v = on ? "true" : "false";
    const auto block = registry::block_of(s.registry_state());
    const auto state = block ? registry::state_of(*block, props) : std::nullopt;
    return state ? BlockState::registered(*state) : s;
}

// The fire set at an empty cell where it can stay: soul fire on soul sand
// and soul soil, else fire with the faces of its flammable neighbors.
std::optional<BlockState> fire_to_set(RuleContext& ctx, BlockPos target, std::optional<Direction> face = {}) {
    if (!in_world(ctx.world(), target) || !ctx.block(target).is_air()) return std::nullopt;
    const auto below = name_of(ctx.block(target.relative(Direction::down)));
    const auto release = ctx.bundle().schema.content_release;
    const auto fire = below == "soul_sand" || below == "soul_soil"
                          ? BlockState::registered(registry::block(*registry::find_block(release, "soul_fire")).default_state)
                          : fire_of_age(ctx, target, 0);
    if (!stays(ctx, target, fire) && (!face || !can_light_portal(ctx, target, *face))) return std::nullopt;
    return fire;
}

// The best ignite odds beside an empty cell; 0 for a cell that is not empty.
int ignite_odds_at(RuleContext& ctx, BlockPos pos) {
    if (!ctx.block(pos).is_air()) return 0;
    int best = 0;
    for (const auto d : contracts::all_directions) best = std::max<int>(best, odds(ctx.block(pos.relative(d))).ignite);
    return best;
}
} // namespace

bool is_fire(BlockState s) { return s.is(BlockType::other) && name_of(s) == "fire"; }

void extinguish_splash(RuleContext& ctx, BlockPos pos) {
    if (!ctx.world().contains_y(pos.y) || !ctx.chunk_generation(contracts::chunk_of(pos))) return;
    const auto state = ctx.block(pos);
    if (is_fire(state) || is_soul_fire(state)) {
        set_block(ctx, pos, blocks::air());
    } else if (state.is(BlockType::other)) {
        const auto name = name_of(state);
        if ((name == "campfire" || name == "soul_campfire" || name.ends_with("candle") ||
             name.ends_with("candle_cake")) && value_of(state, "lit") == "true")
            set_block(ctx, pos, lit(state, false));
    }
}

std::optional<bool> fire_item(std::uint16_t item) {
    static const auto flint = items::by_name("minecraft:flint_and_steel"), charge = items::by_name("minecraft:fire_charge");
    if (flint && item == *flint) return false;
    if (charge && item == *charge) return true;
    return std::nullopt;
}

// Flint and steel and fire charges used on a block's face (both official
// servers; flint_and_steel_use, fire_charge_use, client/fire_items): an unlit
// campfire, soul campfire, candles or candle cake not in water is lit;
// otherwise fire goes into the cell beside the face when it is air and fire
// can stay there (soul fire on soul sand and soul soil). On a complete
// portal frame a player can also ignite the opening from a side or the ceiling. The pitch
// draws from the level random first: one float for flint and steel, two for
// a fire charge; fire set draws its tick's delay after that. Nothing else
// does anything, nor draws. Flint and steel's sound (item.flintandsteel.use,
// heard by the others: client/ench_unbreaking; its pitch 0.8 to 1.2 by
// minecraft.wiki, from that draw) plays at the block lit or the fire set;
// under player rules a successful charge reaches the user too.
// Its two draws preserve the existing random stream. A triangular
// pitch agrees with the measured distribution on both releases.
bool light_with(RuleContext& ctx, BlockPos pos, Direction face, bool charge, contracts::PlayerKey user) {
    const auto sound = [&](BlockPos at) {
        const float draw = ctx.random_float();
        if (charge) {
            const float second = ctx.random_float();
            if (contracts::has_player_rules(ctx.bundle().rules->id))
                play_sound(ctx, at, contracts::SoundEvent::fire_charge_use, 1.0f + (draw - second) * 0.2f);
        } else play_sound(ctx, at, contracts::SoundEvent::flint_and_steel_use, 0.8f + draw * 0.4f, user);
    };
    if (const auto s = ctx.block(pos); lightable(s)) {
        sound(pos);
        set_block(ctx, pos, lit(s));
        vibration::block(ctx, vibration::Event::block_change, pos, user);
        return true;
    }
    const auto target = pos.relative(face);
    const auto fire = fire_to_set(ctx, target, face);
    if (!fire) return false;
    sound(target);
    set_block(ctx, target, *fire);
    vibration::block(ctx, vibration::Event::block_place, target, user);
    return true;
}

void crystal_fire(RuleContext& ctx, BlockPos pos) {
    if (!in_world(ctx.world(), pos) || !ctx.block(pos).is_air()) return;
    set_block(ctx, pos, fire_of_age(ctx, pos, 0));
}

// A dispenser's flint and steel (both official servers; dispenser_flint):
// fire into the cell in front as above, else a campfire or candles there
// lit, else TNT there primed; no sound draws.
void ignite_blast_cell(RuleContext& ctx, BlockPos pos) {
    if (!ctx.block(pos).is_air() || pos.y <= ctx.world().min_y) return;
    const auto below = ctx.block(pos.relative(Direction::down));
    if (!sturdy_top(below, ctx.bundle().schema.content_release)) return;
    if (const auto fire = fire_to_set(ctx, pos)) set_block(ctx, pos, *fire);
}

bool dispense_fire(RuleContext& ctx, BlockPos front) {
    if (const auto fire = fire_to_set(ctx, front)) {
        set_block(ctx, front, *fire);
        vibration::block(ctx, vibration::Event::block_place, front); // sensor_machines
        return true;
    }
    if (const auto s = ctx.block(front); lightable(s)) {
        set_block(ctx, front, lit(s));
        return true;
    }
    return is_tnt(ctx.block(front)) && prime_used(ctx, front);
}

// Lava setting fire in its random ticks (the official 1.21.8 server;
// lava_fire; minecraft.wiki "Lava"): with doFireTick (and, from 1.21.5, a
// player near or allowFireTicksAwayFromPlayer), it draws n = nextInt(3). For
// n > 0 it steps n times from itself, each step to x - 1 + nextInt(3), one
// up, z - 1 + nextInt(3) from the last: air there with a neighbor that lava
// ignites (ignited_by_lava) takes fire, which ends it, and a block that
// blocks motion ends it. For n = 0 it tries three cells x - 1 + nextInt(3),
// z - 1 + nextInt(3) at its own height: one that lava ignites with air above
// sets fire above it. Fire on soul sand or soul soil is soul fire.
void lava_random_tick(RuleContext& ctx, BlockPos pos) {
    if (ctx.game_rule("doFireTick") == 0) return;
    if (ctx.bundle().schema.game_rule("allowFireTicksAwayFromPlayer") && ctx.game_rule("allowFireTicksAwayFromPlayer") == 0
        && !ctx.player_near(contracts::chunk_of(pos)))
        return;
    const auto ignites = [&](BlockPos p) {
        const auto s = ctx.block(p);
        return !s.is_unloaded() && ignited_by_lava(s);
    };
    const auto set_fire = [&](BlockPos p) {
        const auto below = name_of(ctx.block(p.relative(Direction::down)));
        const auto release = ctx.bundle().schema.content_release;
        const auto soul = below == "soul_sand" || below == "soul_soil";
        set_block(ctx, p, soul ? BlockState::registered(registry::block(*registry::find_block(release, "soul_fire")).default_state)
                               : fire_of_age(ctx, p, 0));
    };
    const int n = ctx.random_int(3);
    if (n > 0) {
        auto p = pos;
        for (int i = 0; i < n; ++i) {
            p = {p.x + ctx.random_int(3) - 1, p.y + 1, p.z + ctx.random_int(3) - 1};
            if (!ctx.world().contains_y(p.y)) return;
            const auto s = ctx.block(p);
            if (s.is_unloaded()) return;
            if (s.is_air()) {
                if (std::ranges::any_of(contracts::all_directions, [&](Direction d) { return ignites(p.relative(d)); })) {
                    set_fire(p);
                    return;
                }
            } else if (const auto state = physics::registry_state_of(s); state && registry::solid(*state)) {
                return;
            }
        }
        return;
    }
    for (int i = 0; i < 3; ++i) {
        const BlockPos p{pos.x + ctx.random_int(3) - 1, pos.y, pos.z + ctx.random_int(3) - 1};
        if (ctx.block(p).is_unloaded()) return;
        const auto up = p.relative(Direction::up);
        if (ctx.world().contains_y(up.y) && ctx.block(up).is_air() && ignites(p)) set_fire(up);
    }
}

int fire_contact(RuleContext& ctx, const physics::Aabb& entity) {
    const auto box = entity.deflate(1.0e-5);
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    int damage = -1;
    for (auto x = cell(box.min_x); x <= cell(box.max_x); ++x)
        for (auto y = cell(box.min_y); y <= cell(box.max_y); ++y)
            for (auto z = cell(box.min_z); z <= cell(box.max_z); ++z) {
                if (!ctx.world().contains_y(y)) continue;
                const auto s = ctx.block({x, y, z});
                if (is_fire(s) || is_soul_fire(s)) damage = std::max(damage, 0) + (is_soul_fire(s) ? 2 : 1);
            }
    return damage;
}

bool in_lava(RuleContext& ctx, const physics::Aabb& entity, double* depth) {
    const auto box = entity.deflate(0.001);
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    bool inside = false;
    double deepest = 0.0;
    for (auto x = cell(box.min_x); x <= cell(box.max_x); ++x)
        for (auto y = cell(box.min_y); y <= cell(box.max_y); ++y)
            for (auto z = cell(box.min_z); z <= cell(box.max_z); ++z) {
                const BlockPos p{x, y, z};
                if (!ctx.world().contains_y(y)) continue;
                const auto s = ctx.block(p);
                if (!is_lava(s)) continue;
                // As water's: 8/9 for a source or falling lava, less by its
                // level, all of the cell under lava; in single precision.
                int level = 0;
                for (const auto& [k, v] : registry::properties(s.registry_state()))
                    if (k == "level") level = std::stoi(v);
                const float height = is_lava(ctx.block(p.relative(Direction::up))) ? 1.0f
                                                                                  : static_cast<float>(level >= 8 || level == 0 ? 8 : 8 - level) / 9.0f;
                const double top = static_cast<double>(static_cast<float>(y) + height);
                if (top < box.min_y) continue;
                inside = true;
                deepest = std::max(deepest, top - box.min_y);
            }
    if (depth) *depth = deepest;
    return inside;
}

bool fire_resistant(const ItemStack& stack) {
    return items::native_resistance(stack.item) == "minecraft:is_fire";
}

bool item_resists(const RuleContext& ctx, const ItemStack& stack, std::string_view type) {
    if (stack.empty() || type.empty()) return false;
    if (ctx.bundle().rules->id == contracts::portal_rules) {
        if (const auto* data = ctx.data(); data && data->item_resists) return data->item_resists(stack, type);
    }
    if (type == "minecraft:in_fire" || type == "minecraft:on_fire" || type == "minecraft:lava" || type == "minecraft:hot_floor")
        return fire_resistant(stack);
    return (type == "minecraft:explosion" || type == "minecraft:player_explosion" || type == "minecraft:bad_respawn_point") &&
           items::native_resistance(stack.item) == "minecraft:is_explosion";
}
bool is_soul_fire(BlockState s) { return s.is(BlockType::other) && name_of(s) == "soul_fire"; }

bool fire_supported(BlockState s, const Near& near, std::string_view release) {
    const auto below = near({0, -1, 0});
    if (is_soul_fire(s)) {
        const auto n = name_of(below);
        return n == "soul_sand" || n == "soul_soil";
    }
    return sturdy_top(below, release)
        || std::ranges::any_of(contracts::all_directions, [&](Direction d) { return flammable(near(BlockPos{}.relative(d))); });
}

void fire_placed(RuleContext& ctx, BlockPos pos, BlockState s, BlockState previous) {
    if (is_fire(s)) schedule_fire(ctx, pos);
    if (same_block(previous, s)) return;
    if (!ignite_portal(ctx, pos) && !stays(ctx, pos, s)) set_block(ctx, pos, blocks::air());
}

void fire_shape_update(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!stays(ctx, pos, s)) {
        set_block(ctx, pos, blocks::air());
        vibration::block(ctx, vibration::Event::block_destroy, pos); // sensor_breaks
    } else if (is_fire(s)) set_block_quiet(ctx, pos, fire_of_age(ctx, pos, age_of(s)));
}

// The biomes of the official tag worldgen/biome/increased_fire_burnout, the
// same in both releases.
static bool humid_biome(std::string_view biome) {
    constexpr std::array<std::string_view, 8> names{"minecraft:bamboo_jungle", "minecraft:mushroom_fields", "minecraft:mangrove_swamp",
                                                    "minecraft:snowy_slopes", "minecraft:frozen_peaks", "minecraft:jagged_peaks",
                                                    "minecraft:swamp", "minecraft:jungle"};
    return std::ranges::find(names, biome) != names.end();
}

void tick_fire(RuleContext& ctx, BlockPos pos, BlockState s) {
    schedule_fire(ctx, pos);
    if (ctx.game_rule("doFireTick") == 0) return;
    // From 1.21.5 fire acts only near players, unless the game rule says.
    if (ctx.bundle().schema.game_rule("allowFireTicksAwayFromPlayer") && ctx.game_rule("allowFireTicksAwayFromPlayer") == 0
        && !ctx.player_near(contracts::chunk_of(pos)))
        return;
    if (!stays(ctx, pos, s)) {
        set_block(ctx, pos, blocks::air());
        return;
    }
    const auto release = ctx.bundle().schema.content_release;
    const auto below = ctx.block(pos.relative(Direction::down));
    const int age = age_of(s);
    if (!infiniburn(below) && near_rain(ctx, pos) && ctx.random_float() < .2f + .03f * age) {
        set_block(ctx, pos, blocks::air());
        return;
    }
    if (const int older = std::min(15, age + ctx.random_int(3) / 2); older != age) set_block_quiet(ctx, pos, fire_of_age(ctx, pos, older));
    if (!infiniburn(below)) {
        if (!flammable_beside(ctx, pos)) {
            if (!sturdy_top(below, release) || age > 3) set_block(ctx, pos, blocks::air());
            return;
        }
        if (age == 15 && ctx.random_int(4) == 0 && !flammable(below)) {
            set_block(ctx, pos, blocks::air());
            return;
        }
    }
    constexpr std::array<std::pair<Direction, int>, 6> sides{{{Direction::east, 300}, {Direction::west, 300}, {Direction::down, 250},
                                                              {Direction::up, 250}, {Direction::north, 300}, {Direction::south, 300}}};
    const bool humid = growth::live(ctx) && humid_biome(ctx.biome_at(pos));
    for (const auto& [d, chance] : sides) burn(ctx, pos.relative(d), humid ? chance - 50 : chance, age);
    const int difficulty = ctx.difficulty();
    for (int dx = -1; dx <= 1; ++dx)
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 4; ++dy) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                const BlockPos q{pos.x + dx, pos.y + dy, pos.z + dz};
                const int ignite = ignite_odds_at(ctx, q);
                if (ignite <= 0) continue;
                const int chance = (ignite + 40 + difficulty * 7) / (age + 30) / (humid ? 2 : 1);
                const int bound = dy > 1 ? 100 + (dy - 1) * 100 : 100;
                if (chance > 0 && ctx.random_int(bound) <= chance && !near_rain(ctx, q))
                    set_block(ctx, q, spread_fire(ctx, q, std::min(15, age + ctx.random_int(5) / 4)));
            }
}

} // namespace circuit::gameplay::detail

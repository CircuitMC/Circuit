// SPDX-License-Identifier: AGPL-3.0-only
#include "passive_spawn.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <array>
#include <set>

namespace circuit::gameplay::animal {
namespace {
using Species = contracts::AnimalSpecies;
constexpr std::size_t per_player = 10;
constexpr int radius = 8;
constexpr int diameter = 2 * radius + 1;

bool counted(const Entity& body) {
    if (!animal_species(body.kind) || body.animal().injury.dead(body.kind) || body.animal_display().persistent)
        return false;
    if (const auto traits = body.animal_traits(); traits.present()) return !traits.persistent;
    const auto& a = body.animal().activity;
    return a.wild() || a.from_spawner() || a.origin == BreedOrigin::born || a.origin == BreedOrigin::walking_born ||
           a.origin == BreedOrigin::flock_born;
}

physics::Aabb adult_box(SpawnSite site) {
    const auto size = dimensions(site.species, 0).value();
    return physics::box_at(site.feet, size.width, size.height);
}

struct Census {
    std::vector<physics::Aabb> occupied;
    std::size_t population{};
    std::vector<std::size_t> local;

    void add(std::span<const Presence> players, ChunkPos chunk) {
        ++population;
        for (std::size_t i = 0; i < players.size(); ++i)
            if (player_near(players.subspan(i, 1), chunk)) ++local[i];
    }
    bool open(std::span<const Presence> players, ChunkPos chunk) const {
        for (std::size_t i = 0; i < players.size(); ++i)
            if (local[i] < per_player && player_near(players.subspan(i, 1), chunk)) return true;
        return false;
    }
};

} // namespace

contracts::AnimalVariant climate_variant(std::string_view biome) noexcept {
    using enum contracts::AnimalVariant;
    if (!biome.starts_with("minecraft:")) return temperate;
    biome.remove_prefix(10);
    // No-NBT cow, pig and chicken summons agreed in all 65 uniform
    // release biomes. Match the registry name, never the local palette ID.
    static constexpr std::string_view warm_biomes[]{
        "badlands", "bamboo_jungle", "basalt_deltas", "crimson_forest", "deep_lukewarm_ocean",
        "desert", "eroded_badlands", "jungle", "lukewarm_ocean", "mangrove_swamp", "nether_wastes",
        "savanna", "savanna_plateau", "soul_sand_valley", "sparse_jungle", "warm_ocean", "warped_forest",
        "windswept_savanna", "wooded_badlands"};
    static constexpr std::string_view cold_biomes[]{
        "cold_ocean", "deep_cold_ocean", "deep_dark", "deep_frozen_ocean", "end_barrens", "end_highlands",
        "end_midlands", "frozen_ocean", "frozen_peaks", "frozen_river", "grove", "ice_spikes", "jagged_peaks",
        "old_growth_pine_taiga", "old_growth_spruce_taiga", "small_end_islands", "snowy_beach", "snowy_plains",
        "snowy_slopes", "snowy_taiga", "stony_peaks", "taiga", "the_end", "windswept_forest",
        "windswept_gravelly_hills", "windswept_hills"};
    static_assert(std::ranges::is_sorted(warm_biomes) && std::ranges::is_sorted(cold_biomes));
    if (std::ranges::binary_search(warm_biomes, biome)) return warm;
    if (std::ranges::binary_search(cold_biomes, biome)) return cold;
    return temperate;
}

std::optional<Species> plains_species(unsigned draw) noexcept {
    if (draw < 12) return Species::sheep;
    if (draw < 22) return Species::chicken;
    if (draw < 32) return Species::pig;
    if (draw < 40) return Species::cow;
    return std::nullopt; // Horse (5) and donkey (1).
}

std::size_t passive_limit(std::span<const Presence> players) {
    std::set<ChunkPos> centers, area;
    for (const auto& p : players) {
        if (p.spectator || !contracts::within_border(p.position)) continue;
        centers.insert(chunk_of(block_of(p.position)));
    }
    for (auto c : centers)
        for (int x = -radius; x <= radius; ++x)
            for (int z = -radius; z <= radius; ++z)
                area.insert({c.x + x, c.z + z});
    return area.size() * per_player / (diameter * diameter);
}

bool natural_range(std::span<const Presence> players, BlockPos spawn, Vec3 feet) {
    if (!contracts::within_border(feet) || !contracts::within_border(spawn)) return false;
    const auto dx = feet.x - (spawn.x + .5), dy = feet.y - (spawn.y + .5), dz = feet.z - (spawn.z + .5);
    return dx * dx + dy * dy + dz * dz >= 24 * 24 &&
           !nearest_player(players, feet, 24) && nearest_player(players, feet, 128).has_value();
}

bool grass_site(RuleContext& ctx, SpawnSite site, std::span<const physics::Aabb> occupied) {
    if (site.age || !contracts::within_border(site.feet) || !ctx.world().contains_position_y(site.feet.y)) return false;
    const GroundView ground{ctx.world(),
        [&](ChunkPos chunk) { return ctx.chunk_generation(chunk).has_value(); },
        [&](BlockPos p) {
            const auto s = ctx.block(p);
            if (s.is_unloaded()) return GroundCell::unknown;
            if (s.is_air()) return GroundCell::open;
            if (s.is(BlockType::other)) {
                const auto id = registry::block_of(s.registry_state());
                if (id && registry::game_name(*id) == "grass_block" &&
                    registry::block(*id).default_state == s.registry_state()) return GroundCell::solid;
            }
            return GroundCell::barrier;
        }};
    return check_ground_group(ground, std::array{site}, occupied).front() == SiteStatus::clear &&
           ctx.light(block_of(site.feet)) >= 9;
}

void place_passive(RuleContext& ctx, SpawnSite site, bool cage) {
    Entity body{animal_kind(site.species).value()};
    body.position = site.feet;
    auto& p = body.animal();
    if (body.kind == EntityKind::cow)
        p.activity.origin = cage ? BreedOrigin::cage_cow : BreedOrigin::wild_cow;
    else p.activity.origin = cage ? BreedOrigin::cage_flock : BreedOrigin::wild_flock;
    if (!cage && site.species != Species::sheep && ctx.bundle().protocol == 772)
        p.variant = climate_variant(ctx.biome_at(contracts::block_of(site.feet)));
    p.activity.yaw = 360.F * ctx.random_float();
    if (body.kind == EntityKind::chicken) p.timers.egg_lay_time = 6000 + ctx.random_int(6000);
    const auto id = ctx.spawn_entity(body);
    detail::record_spawn(ctx, id, *ctx.peek_entity(id));
}

namespace {
void restart(RuleContext& ctx, BlockPos pos, contracts::PassiveSpawner& cage) {
    const auto span = cage.max_delay - cage.min_delay;
    cage.delay = static_cast<std::int16_t>(cage.min_delay + (span ? ctx.random_int(span) : 0));
    ctx.record(TraceKind::spawner_reset, pos, 1);
    // Block events precede block entities. Delivery belongs to the next
    // active event phase, after confirming that a cage still occupies pos.
    detail::queue_block_event(ctx, {pos, BlockType::other, 1, 0});
}

// Draw each component in a separate statement. Failed positions consume
// only the placement draws. The exact external sequence is not known.
double cage_axis(RuleContext& ctx, int cell, int range) {
    const double a = ctx.random_double();
    const double b = ctx.random_double();
    return cell + .5 + (a - b) * range;
}
} // namespace

void tick_spawner(RuleContext& ctx, BlockPos pos) {
    if (ctx.dimension() != contracts::DimensionId::overworld || ctx.bundle().rules->id != contracts::portal_rules ||
        !ctx.final_ids()) return;
    const auto* current = ctx.peek_block_entity(pos);
    if (!current || !current->spawner) return;
    const Vec3 center{pos.x + .5, pos.y + .5, pos.z + .5};
    if (!ctx.nearest_player(center, current->spawner->activation_range)) return;
    auto& cage = *ctx.block_entity(pos)->spawner;
    if (cage.delay == -1) restart(ctx, pos, cage);
    if (cage.delay > 0) {
        --cage.delay;
        return;
    }

    const int range = cage.spawn_range;
    const auto zone = physics::box_at({center.x, double(pos.y), center.z}, 1., 1.).inflate(range, range, range);
    // Include loaded bodies straddling the edge, then test their actual
    // dimensions. The nearby limit is specific to the configured species.
    const int outer = range + 2;
    const BlockPos low{pos.x - outer, pos.y - outer, pos.z - outer};
    const BlockPos high{pos.x + outer, pos.y + outer, pos.z + outer};
    std::vector<physics::Aabb> occupied;
    int nearby = 0;
    const auto kind = *animal_kind(cage.species);
    for (const auto id : ctx.entities_in_cells(low, high)) {
        const auto* body = ctx.peek_entity(id);
        if (!body || (!animal_species(body->kind) && body->kind != EntityKind::boat &&
                      body->kind != EntityKind::minecart)) continue;
        const auto box = detail::entity_box(*body);
        if (!zone.intersects(box)) continue;
        if (body->kind == kind && !body->animal().injury.dead(kind) && ++nearby >= cage.nearby) {
            restart(ctx, pos, cage);
            return;
        }
        occupied.push_back(box);
    }
    for (const auto& presence : ctx.presences()) {
        if (presence.spectator) continue;
        const auto box = player::body(presence.position, ctx.player_pose(presence.player));
        if (zone.intersects(box)) occupied.push_back(box);
    }

    bool placed{};
    for (int i = 0; i < cage.count && nearby < cage.nearby; ++i) {
        const auto x = cage_axis(ctx, pos.x, range);
        const double y = pos.y + ctx.random_int(3) - 1;
        const auto z = cage_axis(ctx, pos.z, range);
        const SpawnSite site{cage.species, 0, {x, y, z}};
        if (!grass_site(ctx, site, occupied)) continue;
        if (!ctx.can_spawn_linked(1)) break;
        occupied.push_back(adult_box(site));
        place_passive(ctx, site, true);
        ctx.record(TraceKind::level_event, pos, 2004);
        ++nearby;
        placed = true;
    }
    // A failed placement at zero retries on the next active tick.
    if (placed) restart(ctx, pos, cage);
}

void natural_groups(RuleContext& ctx, BlockPos spawn, std::vector<ChunkPos> ticking) {
    if (ctx.dimension() != contracts::DimensionId::overworld || ctx.bundle().rules->id != contracts::portal_rules ||
        !ctx.final_ids() || !ctx.now() || ctx.now() % 400 || ticking.empty() || !ctx.game_rule("doMobSpawning")) return;
    const auto players = ctx.presences();
    const auto limit = passive_limit(players);
    if (!limit) return;
    Census census;
    census.local.resize(players.size());
    constexpr auto edge = contracts::world_border;
    for (auto id : ctx.entities_in_cells({-edge, INT32_MIN, -edge}, {edge - 1, INT32_MAX, edge - 1})) {
        const auto* body = ctx.peek_entity(id);
        if (!body) continue;
        if (counted(*body)) census.add(players, chunk_of(block_of(body->position)));
        if (animal_species(body->kind) || body->kind == EntityKind::boat || body->kind == EntityKind::minecart)
            census.occupied.push_back(detail::entity_box(*body));
    }

    // This experimental sampler uses the journaled level stream. A clear
    // grass surface gives one valid height in the column. Preserve misses
    // against taller terrain and never probe inactive neighboring columns.
    std::ranges::sort(ticking);
    const auto order = random_tick_order(ticking);
    for (const auto source : order) {
        if (census.population >= limit) break;
        if (!census.open(players, source)) continue;
        int x = source.x * 16 + ctx.random_int(16);
        int z = source.z * 16 + ctx.random_int(16);
        const auto top = ctx.column_top(x, z);
        if (!top || *top < ctx.world().min_y || !ctx.world().contains_y(*top + 1)) continue;
        const int y = ctx.world().min_y + ctx.random_int(*top - ctx.world().min_y + 2);
        if (y != *top + 1) continue;
        const auto species = plains_species(ctx.random_int(46));
        if (!species) continue;
        std::array<SpawnSite, 4> group{};
        std::size_t count{};
        for (std::size_t i = 0; i < group.size(); ++i) {
            if (i) {
                x += ctx.random_int(6);
                x -= ctx.random_int(6);
                z += ctx.random_int(6);
                z -= ctx.random_int(6);
            }
            const SpawnSite site{*species, 0, {x + .5, static_cast<double>(y), z + .5}};
            if (!natural_range(players, spawn, site.feet)) continue;
            const auto owner = chunk_of(block_of(site.feet));
            if (!std::ranges::binary_search(ticking, owner) || !census.open(players, owner) ||
                !grass_site(ctx, site, census.occupied)) continue;
            census.occupied.push_back(adult_box(site));
            group[count++] = site;
        }
        if (!count) continue;
        // Test the whole batch before taking any UUID. A started group
        // may cross the nominal cap. No new group may start afterwards.
        if (!ctx.can_spawn_linked(static_cast<unsigned>(count))) return;
        for (const auto& site : std::span(group).first(count)) {
            place_passive(ctx, site);
            census.add(players, chunk_of(block_of(site.feet)));
        }
    }
}

} // namespace circuit::gameplay::animal

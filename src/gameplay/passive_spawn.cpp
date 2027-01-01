// SPDX-License-Identifier: AGPL-3.0-only
#include "passive_spawn.hpp"
#include "creeper.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/game_data.hpp>
#include "mob_spawner.hpp"
#include "monster_habitat.hpp"
#include <circuit/gameplay/spawner.hpp>
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <tuple>

namespace circuit::gameplay::animal {
namespace {
using Species = contracts::AnimalSpecies;
constexpr std::size_t per_player = 10;

bool wildlife_group(EntityKind kind) {
    using enum EntityKind;
    switch (kind) {
    case wolf: case parrot: case ocelot: case turtle: case frog: case armadillo:
    case goat: case panda: case fox: case rabbit: case polar_bear: case mooshroom:
    case horse: case donkey: case llama: case camel:
        return true;
    default: return false;
    }
}

bool terrain(RuleContext& ctx, EntityKind kind, BlockPos site, bool born = false) {
    const auto floor = ctx.block(site.relative(contracts::Direction::down));
    const auto id = physics::registry_state_of(floor);
    const auto block = id ? registry::block_of(*id) : std::nullopt;
    if (!block || (!born && ctx.light(site) < 9)) return false;
    const auto soil = registry::game_name(*block);
    const auto tag = [&](std::string_view name, bool fallback) {
        if (const auto* data = ctx.data(); data && data->block_tag_protocol == ctx.bundle().protocol) {
            auto it = data->block_tags.find(name);
            if (it != data->block_tags.end()) return std::ranges::binary_search(it->second, *block);
        }
        return fallback;
    };
    const bool grass = soil == "grass_block";
    const bool snowy = soil == "snow_block" || soil == "snow";
    const bool sand = soil == "sand" || soil == "red_sand" || soil == "suspicious_sand";
    const bool taiga = grass || snowy || soil == "coarse_dirt" || soil == "podzol";
    using enum EntityKind;
    switch (kind) {
    case armadillo: return tag("minecraft:armadillo_spawnable_on",
        grass || soil.ends_with("terracotta") || soil == "red_sand" || soil == "coarse_dirt");
    case wolf: return tag("minecraft:wolves_spawnable_on", taiga);
    case fox: return tag("minecraft:foxes_spawnable_on", taiga);
    case goat: return tag("minecraft:goats_spawnable_on",
        grass || snowy || soil == "stone" || soil == "gravel" || soil == "packed_ice");
    case rabbit: return tag("minecraft:rabbits_spawnable_on", grass || snowy || soil == "sand");
    case parrot: return tag("minecraft:parrots_spawnable_on",
        grass || soil.ends_with("_leaves") || soil.ends_with("_log"));
    case frog: return tag("minecraft:frogs_spawnable_on", grass || soil == "mud" || soil.ends_with("mangrove_roots"));
    case camel: return tag("minecraft:camels_spawnable_on", sand);
    case mooshroom: return tag("minecraft:mooshrooms_spawnable_on", soil == "mycelium");
    case turtle: return sand && site.y < ctx.overworld_sea_level() + 4;
    case polar_bear: return grass || snowy ||
        (ctx.biome_at(site).ends_with("frozen_ocean") && tag("minecraft:polar_bears_spawnable_on_alternate", soil == "ice"));
    case ocelot: return (grass || soil.ends_with("_leaves")) && site.y >= ctx.overworld_sea_level();
    default: return tag("minecraft:animals_spawnable_on", grass);
    }
}

void wild_group(RuleContext& ctx, EntityKind kind, std::span<const Vec3> group, spawning::Census& census) {
    using namespace contracts::wildlife;
    std::optional<std::uint16_t> coat;
    for (std::size_t i = 0; i < group.size(); ++i) {
        Entity actor{kind};
        actor.position = group[i];
        detail::prepare_hostile_mob(ctx, actor);
        auto& m = actor.mob();
        m.yaw = m.head_yaw = 360.f * ctx.random_float();
        auto& p = m.edit_equipped().profile;
        if (kind == EntityKind::horse) {
            auto& h = std::get<contracts::MountData>(p.data);
            if (!coat) coat = h.variant & 255;
            else h.variant = (h.variant & 0xff00) | *coat;
        }
        if (i && kind != EntityKind::parrot && kind != EntityKind::frog && kind != EntityKind::turtle &&
            ((kind == EntityKind::polar_bear || (kind == EntityKind::fox && i >= 2)) || ctx.random_float() < .05f)) {
            p.age = -24000;
            if (kind == EntityKind::goat) as<Goat>(p).left = as<Goat>(p).right = false;
        }
        const auto id = ctx.spawn_entity(actor);
        detail::record_spawn(ctx, id, *ctx.peek_entity(id));
        census.add(chunk_of(block_of(group[i])));
    }
}

bool counted(const Entity& body) {
    if (wildlife_group(body.kind)) {
        const auto& p = body.mob().equipped().profile;
        if (!body.mob().health || body.mob().persistent || body.animal_display().persistent) return false;
        if (const auto* mount = std::get_if<contracts::MountData>(&p.data)) return !mount->tame;
        return true;
    }
    if (body.kind == EntityKind::cat)
        return body.mob().health > 0.f && !body.mob().persistent && !body.mob().cat().profile.owner;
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

// Cats use their own collision dimensions and stream, including at hut
// sites. A litter and an ordinary livestock group have different origins.
std::optional<physics::Aabb> cat_site(RuleContext& ctx, Vec3 feet, std::span<const physics::Aabb> occupied) {
    const auto cell = block_of(feet);
    if (!contracts::within_border(feet) || !ctx.world().contains_y(cell.y) || !cat_ground(ctx, cell)) return {};
    const auto* shape = entity_descriptor(EntityKind::cat);
    const auto box = physics::box_at(feet, shape->width, shape->height);
    if (!spawning::spawn_space(ctx, box, false) ||
        std::ranges::any_of(occupied, [&](const auto& other) { return box.intersects(other); })) return {};
    return box;
}

void place_cat(RuleContext& ctx, Vec3 feet) {
    Entity cat{EntityKind::cat};
    cat.position = feet;
    detail::prepare_hostile_mob(ctx, cat);
    cat.mob().yaw = cat.mob().head_yaw = 360.f * ctx.random_float();
    const auto id = ctx.spawn_entity(cat);
    detail::record_spawn(ctx, id, *ctx.peek_entity(id));
}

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
    return spawning::population_limit(players, per_player);
}

bool grass_site(RuleContext& ctx, SpawnSite site, std::span<const physics::Aabb> occupied, bool born) {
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
           (born || ctx.light(block_of(site.feet)) >= 9);
}

void place_passive(RuleContext& ctx, SpawnSite site, bool cage, bool baby) {
    Entity body{animal_kind(site.species).value()};
    body.position = site.feet;
    auto& p = body.animal();
    const bool cow = body.kind == EntityKind::cow;
    p.activity.origin = cage ? local_origin(body.kind, ctx.dimension(), cow ? BreedOrigin::cage_cow : BreedOrigin::cage_flock)
                             : cow ? BreedOrigin::wild_cow : BreedOrigin::wild_flock;
    if (!cage && site.species != Species::sheep && ctx.bundle().protocol == 772)
        p.variant = climate_variant(ctx.biome_at(contracts::block_of(site.feet)));
    p.activity.yaw = 360.F * ctx.random_float();
    if (body.kind == EntityKind::chicken) p.timers.egg_lay_time = 6000 + ctx.random_int(6000);
    if (baby) {
        // No walking adult profile admits a negative age: the young start
        // with the state of a birth.
        AnimalTraits traits;
        traits.mobile = true;
        traits.persistent = false;
        traits.yaw = p.activity.yaw;
        p.activity.origin = BreedOrigin::born;
        p.activity.yaw = 0.f;
        p.timers.age = -24000;
        if (!body.set_animal_traits(traits)) throw std::logic_error("invalid young animal");
    }
    const auto id = ctx.spawn_entity(body);
    detail::record_spawn(ctx, id, *ctx.peek_entity(id));
}

namespace {
void draw_candidate(RuleContext& ctx, contracts::PassiveSpawner& cage, contracts::cage_plan::Record* plan) {
    if (!plan || !*plan || (*plan)->potentials.empty()) return;
    const auto& rows = (*plan)->potentials;
    std::int64_t total{};
    for (const auto& row : rows) total += row.weight;
    auto at = static_cast<std::int64_t>(ctx.random_int(static_cast<std::int32_t>(total)));
    auto row = rows.begin();
    while (at >= row->weight) at -= (row++)->weight;
    if (row->data == (*plan)->current) return;
    auto next = **plan;
    next.current = row->data;
    if (!set_spawner_target(cage, next.current.creature.id)) throw std::logic_error("unknown spawner candidate");
    *plan = contracts::cage_plan::Record(std::move(next));
}

void restart(RuleContext& ctx, BlockPos pos, contracts::PassiveSpawner& cage, EntityId cart,
             contracts::cage_plan::Record* plan = nullptr) {
    const auto span = cage.max_delay - cage.min_delay;
    cage.delay = static_cast<std::int16_t>(cage.min_delay + (span ? ctx.random_int(span) : 0));
    // Recorded on both official servers (spawnerA): every pulse draws the
    // creature of the next one by weight.
    draw_candidate(ctx, cage, plan);
    if (cart.value) {
        ctx.record(TraceKind::cart_spawner_reset, pos, cart.value);
        return;
    }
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

namespace {
// Light levels of a candidate replace the ground and light it needs otherwise.
bool lit_site(RuleContext& ctx, SpawnSite site, std::span<const physics::Aabb> occupied, const contracts::cage_plan::LightRule& rule) {
    const auto cell = block_of(site.feet);
    if (!contracts::within_border(site.feet) || !ctx.world().contains_y(cell.y) || !ctx.chunk_generation(chunk_of(cell)) ||
        !ctx.spawn_light_ready(chunk_of(cell))) return false;
    const auto box = adult_box(site);
    return spawning::spawn_space(ctx, box, false) &&
           std::ranges::none_of(occupied, [&](const auto& other) { return box.intersects(other); }) &&
           rule.admits(ctx.block_light(cell), ctx.sky_light(cell));
}
} // namespace

static void cycle(RuleContext& ctx, BlockPos pos, contracts::PassiveSpawner& cage, EntityId cart,
                  contracts::cage_plan::Record* plan = nullptr) {
    const Vec3 center{pos.x + .5, pos.y + .5, pos.z + .5};
    if (cage.delay == -1) restart(ctx, pos, cage, cart, plan);
    if (cage.delay > 0) {
        --cage.delay;
        return;
    }

    if (cart.value && !cage.code()) {
        restart(ctx, pos, cage, cart, plan);
        return;
    }
    if (plan && *plan && !(*plan)->drawn()) draw_candidate(ctx, cage, plan);
    const int range = cage.spawn_range;
    const auto zone = physics::box_at({center.x, double(pos.y), center.z}, 1., 1.).inflate(range, range, range);
    // Include loaded bodies straddling the edge, then test their actual
    // dimensions. The nearby limit is specific to the configured species.
    const int outer = range + 2;
    const BlockPos low{pos.x - outer, pos.y - outer, pos.z - outer};
    const BlockPos high{pos.x + outer, pos.y + outer, pos.z + outer};
    std::vector<physics::Aabb> occupied;
    int nearby = 0;
    const auto kind = spawner_kind(cage).value();
    if (kind == EntityKind::happy_ghast && ctx.bundle().protocol != 772) return;
    for (const auto id : ctx.entities_in_cells(low, high)) {
        const auto* body = ctx.peek_entity(id);
        if (!body) continue;
        if (cage.extended()) {
            if (!body->fish_family() && !spawning::blocks_monster_spawn(*body)) continue;
        } else if (!animal_species(body->kind) && body->kind != EntityKind::boat &&
                   body->kind != EntityKind::minecart) continue;
        const auto box = detail::entity_box(*body);
        if (!zone.intersects(box)) continue;
        if (body->kind == kind) {
            const bool alive = !cage.extended() ? !body->animal().injury.dead(kind) :
                body->fish_family() ? body->fish().health > 0 :
                body->undead_family() ? body->undead().health > 0 :
                body->has_ground_body() ? body->hostile_mob().health > 0 : body->endermite().health > 0;
            if (alive && ++nearby >= cage.nearby) {
                restart(ctx, pos, cage, cart, plan);
                return;
            }
        }
        occupied.push_back(box);
    }
    for (const auto& presence : ctx.presences()) {
        if (presence.spectator) continue;
        const auto box = player::body(presence.position, ctx.player_pose(presence.player));
        if (zone.intersects(box)) occupied.push_back(box);
    }

    bool placed{};
    const auto chosen = plan ? *plan : contracts::cage_plan::Record{};
    const auto* candidate = chosen ? &chosen->current : nullptr;
    for (int i = 0; i < cage.count && nearby < cage.nearby; ++i) {
        auto x = cage_axis(ctx, pos.x, range);
        double y = pos.y + ctx.random_int(3) - 1;
        auto z = cage_axis(ctx, pos.z, range);
        if (candidate && candidate->creature.position) std::tie(x, y, z) = std::tie(candidate->creature.position->x,
            candidate->creature.position->y, candidate->creature.position->z);
        if (cage.extended()) {
            if (!place_caged_mob(ctx, kind, {x, y, z}, occupied, candidate)) continue;
        } else {
            const SpawnSite site{cage.species, 0, {x, y, z}};
            if (candidate && candidate->light ? !lit_site(ctx, site, occupied, *candidate->light)
                                              : !grass_site(ctx, site, occupied)) continue;
            if (!ctx.can_spawn_linked(1)) break;
            occupied.push_back(adult_box(site));
            place_passive(ctx, site, true, candidate && candidate->creature.baby);
        }
        ctx.record(TraceKind::level_event, pos, 2004);
        ++nearby;
        placed = true;
    }
    // A failed placement at zero retries on the next active tick.
    if (placed) restart(ctx, pos, cage, cart, plan);
}

void tick_spawner(RuleContext& ctx, BlockPos pos) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.final_ids()) return;
    const auto* current = ctx.peek_block_entity(pos);
    if (!current || !current->spawner) return;
    const Vec3 center{pos.x + .5, pos.y + .5, pos.z + .5};
    if (!ctx.nearest_player(center, current->spawner->activation_range)) return;
    auto* box = ctx.block_entity(pos);
    cycle(ctx, pos, *box->spawner, {}, &box->plan);
}

void tick_cart_spawner(RuleContext& ctx, EntityId id) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.final_ids()) return;
    const auto* e = ctx.peek_entity(id);
    if (!e || e->kind != EntityKind::minecart || e->minecart().load.type() != CartType::spawner) return;
    const auto pos = block_of(e->position);
    const Vec3 center{pos.x + .5, pos.y + .5, pos.z + .5};
    const auto load = e->minecart().load;
    if (!ctx.nearest_player(center, load->cage->activation_range)) return;
    auto data = *load;
    cycle(ctx, pos, *data.cage, id);
    // A successful placement can reallocate entity storage.
    if (*data.cage != *load->cage) ctx.entity(id)->minecart().load = CartRecord(std::move(data));
}

// Recorded on both official servers in 1024 new columns of one seed: 44 and 47
// of them had animals when they first loaded, whatever doMobSpawning said and
// without a player. Groups of the biome's creatures follow each other with its
// generation chance. Members stand on block corners inside the column, each
// try up to four blocks from the last. One in twenty after the first is young.
// The surface has the open sky above it, so the light is not asked for.
void first_animals(RuleContext& ctx, ChunkPos column, std::uint64_t seed) {
    if (ctx.dimension() != contracts::DimensionId::overworld || ctx.bundle().rules->id != contracts::portal_rules ||
        !ctx.final_ids()) return;
    const int west = column.x * 16, north = column.z * 16;
    if (!contracts::within_border(BlockPos{west, 0, north}) || !contracts::within_border(BlockPos{west + 15, 0, north + 15})) return;
    const auto surface = [&](int x, int z) -> std::optional<BlockPos> {
        const auto top = ctx.column_top(x, z);
        if (!top || !ctx.world().contains_y(*top) || !ctx.world().contains_y(*top + 2)) return {};
        return BlockPos{x, *top + 1, z};
    };
    const auto middle = surface(west + 8, north + 8);
    const auto* table = middle ? ctx.biome_population(ctx.biome_at(*middle)) : nullptr;
    if (!table) return;
    const auto& pool = table->pool(BiomePopulation::Category::creature);
    if (!pool.total) return;
    const auto key = Rng::derive({seed, static_cast<std::uint32_t>(column.x), static_cast<std::uint32_t>(column.z),
                                  0x68657264ULL}).next();
    ctx.with_random(LevelRandom(static_cast<std::int64_t>(key)), [&] {
        spawning::Census census({}, per_player);
        // The chance of a data pack can be as high as one.
        for (int group = 0; group < 16 && ctx.random_float() < table->generation_chance; ++group) {
            const auto* chosen = spawning::choose(ctx, pool);
            if (!chosen) return;
            const int size = chosen->minimum + ctx.random_int(std::max(1, chosen->maximum - chosen->minimum + 1));
            int x = west + ctx.random_int(16), z = north + ctx.random_int(16);
            const int home_x = x, home_z = z;
            const auto species = chosen->kind ? animal_species(*chosen->kind) : std::nullopt;
            const bool wild = chosen->kind && wildlife_group(*chosen->kind);
            std::vector<Vec3> members;
            for (int member = 0; member < std::min(size, 16); ++member) {
                bool placed = false;
                for (int attempt = 0; !placed && attempt < 4; ++attempt) {
                    if (const auto cell = surface(x, z); cell && (species || wild)) {
                        const auto* shape = entity_descriptor(*chosen->kind);
                        const double width = shape->width;
                        const Vec3 feet{std::clamp<double>(x, west + width, west + 16. - width), static_cast<double>(cell->y),
                                        std::clamp<double>(z, north + width, north + 16. - width)};
                        const auto box = physics::box_at(feet, shape->width, shape->height);
                        const bool open = std::ranges::none_of(census.occupied, [&](const auto& o) { return box.intersects(o); });
                        if (open && (wild ? terrain(ctx, *chosen->kind, block_of(feet), true) && spawning::spawn_space(ctx, box, false)
                                          : grass_site(ctx, {*species, 0, feet}, census.occupied, true))) {
                            members.push_back(feet);
                            census.occupied.push_back(box);
                            placed = true;
                        }
                    }
                    const auto step = [&] { const int a = ctx.random_int(5); return a - ctx.random_int(5); };
                    x += step();
                    z += step();
                    while (x < west || x > west + 15 || z < north || z > north + 15) {
                        x = home_x + step();
                        z = home_z + step();
                    }
                }
            }
            if (members.empty()) continue;
            if (!ctx.can_spawn_linked(static_cast<unsigned>(members.size()))) return;
            if (wild) wild_group(ctx, *chosen->kind, members, census);
            else for (std::size_t i = 0; i < members.size(); ++i)
                place_passive(ctx, {*species, 0, members[i]}, false, i && ctx.random_float() < .05f);
        }
    });
}

void natural_groups(RuleContext& ctx, BlockPos spawn, std::vector<ChunkPos> ticking) {
    if (ctx.dimension() != contracts::DimensionId::overworld || ctx.bundle().rules->id != contracts::portal_rules ||
        !ctx.final_ids() || !ctx.now() || ctx.now() % 400 || ticking.empty() || !ctx.game_rule("doMobSpawning")) return;
    const auto players = ctx.presences();
    spawning::Census census(players, per_player);
    if (census.full()) return;
    constexpr auto edge = contracts::world_border;
    for (auto id : ctx.entities_in_cells({-edge, INT32_MIN, -edge}, {edge - 1, INT32_MAX, edge - 1})) {
        const auto* body = ctx.peek_entity(id);
        if (!body) continue;
        census.potential.observe(ctx, *body);
        if (counted(*body)) census.add(chunk_of(block_of(body->position)));
        if (animal_species(body->kind) || body->has_ground_body() || body->kind == EntityKind::boat ||
            body->kind == EntityKind::minecart)
            census.occupied.push_back(detail::entity_box(*body));
    }

    // This experimental sampler uses the journaled level stream. A clear
    // grass surface gives one valid height in the column. Preserve misses
    // against taller terrain and never probe inactive neighboring columns.
    std::ranges::sort(ticking);
    const auto order = random_tick_order(ticking);
    for (const auto source : order) {
        if (census.full()) break;
        if (!census.open(source)) continue;
        int x = source.x * 16 + ctx.random_int(16);
        int z = source.z * 16 + ctx.random_int(16);
        const auto top = ctx.column_top(x, z);
        if (!top || *top < ctx.world().min_y || !ctx.world().contains_y(*top + 1)) continue;
        const int y = ctx.world().min_y + ctx.random_int(*top - ctx.world().min_y + 2);
        const BlockPos origin{x, y, z};
        const auto* pool = ctx.structure_population(origin, BiomePopulation::Category::creature);
        // Structure floors can be below a roof. Preserve the old surface
        // gate and draw count everywhere outside a cat-bearing piece.
        if (y != *top + 1 && (!pool || !pool->permits(EntityKind::cat))) continue;
        const auto* table = ctx.biome_population(ctx.biome_at(origin));
        if (!pool && table) pool = &table->pool(BiomePopulation::Category::creature);
        std::optional<Species> species;
        bool cat = false;
        std::optional<EntityKind> wild;
        int attempts = 4;
        if (pool) {
            const auto* selected = spawning::choose(ctx, *pool);
            if (!selected || !selected->kind) continue;
            cat = *selected->kind == EntityKind::cat;
            species = animal_species(*selected->kind);
            if (wildlife_group(*selected->kind)) wild = *selected->kind;
            if (!cat && ((!species && !wild) || y != *top + 1)) continue;
            attempts = spawning::group_attempts(ctx, *selected);
        } else species = plains_species(ctx.random_int(46));
        if (!cat && !species && !wild) continue;
        const auto kind = cat ? EntityKind::cat : wild ? *wild : *animal_kind(*species);
        std::array<Vec3, 4> group{};
        std::size_t count{};
        for (int i = 0; i < attempts && count < group.size(); ++i) {
            if (i) {
                x += ctx.random_int(6);
                x -= ctx.random_int(6);
                z += ctx.random_int(6);
                z -= ctx.random_int(6);
            }
            const Vec3 feet{x + .5, static_cast<double>(y), z + .5};
            if (!natural_range(ctx, players, spawn, feet)) continue;
            const auto cell = block_of(feet);
            const auto owner = chunk_of(cell);
            if (!std::ranges::binary_search(ticking, owner) || !census.open(owner)) continue;
            physics::Aabb box{};
            if (wild) {
                if (!contracts::within_border(feet) || !terrain(ctx, kind, cell)) continue;
                const auto* shape = entity_descriptor(kind);
                box = physics::box_at(feet, shape->width, shape->height);
                if (!spawning::spawn_space(ctx, box, false) ||
                    std::ranges::any_of(census.occupied, [&](const auto& other) { return box.intersects(other); })) continue;
            } else if (cat) {
                auto available = cat_site(ctx, feet, census.occupied);
                if (!available) continue;
                box = *available;
            } else {
                const SpawnSite site{*species, 0, feet};
                if (!grass_site(ctx, site, census.occupied)) continue;
                box = adult_box(site);
            }
            const auto* local = pool ? ctx.biome_population(ctx.biome_at(cell)) : nullptr;
            const auto* local_pool = ctx.structure_population(cell, BiomePopulation::Category::creature);
            if (!local_pool && local) local_pool = &local->pool(BiomePopulation::Category::creature);
            if ((pool || local_pool) && (!local_pool || !local_pool->permits(kind))) continue;
            if (!census.potential.reserve(cell, kind, local)) continue;
            census.occupied.push_back(box);
            group[count++] = feet;
        }
        if (!count) continue;
        // Test the whole batch before taking any UUID. A started group
        // may cross the nominal cap. No new group may start afterwards.
        if (!ctx.can_spawn_linked(static_cast<unsigned>(count))) return;
        if (wild) {
            wild_group(ctx, kind, std::span(group).first(count), census);
            continue;
        }
        for (const auto feet : std::span(group).first(count)) {
            if (cat) place_cat(ctx, feet);
            else place_passive(ctx, {*species, 0, feet});
            census.add(chunk_of(block_of(feet)));
        }
    }
}

} // namespace circuit::gameplay::animal

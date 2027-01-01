// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_population.hpp"
#include "fish_spawn.hpp"
#include "creeper.hpp"
#include "internal.hpp"
#include "monster_habitat.hpp"
#include <circuit/gameplay/fish.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::gameplay::spawning {

FishHabitat fish_habitat(std::string_view biome) noexcept {
    if (!biome.starts_with("minecraft:")) return {};
    biome.remove_prefix(10);
    // Only the water ambient category draws here. Squid and dolphins
    // use a different population. Mixed weights approximate the cohorts
    // observed in covered tanks in the two releases.
    if (biome == "ocean" || biome == "deep_ocean") return {1};
    if (biome == "cold_ocean" || biome == "deep_cold_ocean") return {1, 1};
    if (biome == "frozen_ocean" || biome == "deep_frozen_ocean") return {0, 1};
    if (biome == "river" || biome == "frozen_river") return {0, 1};
    if (biome == "warm_ocean") return {0, 0, 5, 3};
    if (biome == "lukewarm_ocean" || biome == "deep_lukewarm_ocean") return {3, 0, 5, 1};
    if (biome == "mangrove_swamp") return {0, 0, 1};
    if (biome == "lush_caves") return {0, 0, 1, 0, true};
    return {};
}

bool FishHabitat::permits(EntityKind kind) const noexcept {
    return (kind == EntityKind::cod && cod) || (kind == EntityKind::salmon && salmon) ||
           (kind == EntityKind::pufferfish && puffer) || (kind == EntityKind::tropical_fish && tropical);
}

std::optional<EntityKind> FishHabitat::draw(int roll) const noexcept {
    if (roll < 0 || roll >= total()) return {};
    if (roll < cod) return EntityKind::cod;
    if (roll < cod + salmon) return EntityKind::salmon;
    if (roll < cod + salmon + tropical) return EntityKind::tropical_fish;
    return EntityKind::pufferfish;
}

bool counts_as_water_ambient(const Entity& body) noexcept {
    return body.fish_family() && !body.fish().persistent && !body.fish().from_bucket;
}

namespace {
constexpr int per_player = 20, burst_limit = 8, salmon_limit = 5;

bool fits(RuleContext& ctx, BlockPos cell, const physics::Aabb& box) {
    // A large salmon extends beyond its own column of blocks. A missing
    // neighbor cannot be assumed free, even when the center is in water.
    const auto release = ctx.bundle().schema.content_release;
    for (auto x = static_cast<int>(std::floor(box.min_x)); x < box.max_x; ++x) {
        for (auto z = static_cast<int>(std::floor(box.min_z)); z < box.max_z; ++z) {
            const BlockPos p{x, cell.y, z};
            if (!contracts::within_border(p)) return false;
            const auto state = ctx.block(p);
            if (state.is_unloaded() || is_lava(state)) return false;
            for (const auto& b : physics::collision_boxes(state, release))
                if (box.intersects({x + b.min_x, p.y + b.min_y, z + b.min_z,
                                    x + b.max_x, p.y + b.max_y, z + b.max_z})) return false;
        }
    }
    return true;
}

bool water(RuleContext& ctx, BlockPos p) {
    if (!ctx.chunk_generation(contracts::chunk_of(p)) || !detail::holds_water_fluid(ctx.block(p)) ||
        !detail::holds_water_fluid(ctx.block(p.relative(contracts::Direction::down)))) return false;
    const auto above = ctx.block(p.relative(contracts::Direction::up));
    return !above.is_unloaded() && !is_lava(above) && !detail::is_conductor(above);
}

using Category = BiomePopulation::Category;

const BiomePopulation::Pool* population(RuleContext& ctx, BlockPos site, Category category,
                                        const BiomePopulation* biome) {
    if (const auto* pool = ctx.structure_population(site, category)) return pool;
    return biome ? &biome->pool(category) : nullptr;
}

std::string_view substrate(BlockState s) {
    const auto state = physics::registry_state_of(s);
    const auto block = state ? registry::block_of(*state) : std::nullopt;
    return block ? registry::game_name(*block) : std::string_view{};
}

bool aquatic_site(RuleContext& ctx, BlockPos site, Category category, int sea) {
    // A missing sample also reads as zero. Only bats and glow squid need darkness.
    if ((category == Category::ambient || category == Category::underground) &&
        !ctx.spawn_light_ready(contracts::chunk_of(site))) return false;
    const auto state = ctx.block(site);
    const auto below = ctx.block(site.relative(contracts::Direction::down));
    if (category == Category::ambient) {
        if (!state.is_air() || ctx.sky_light(site) == 15 || ctx.light(site) > 3) return false;
        const auto ground = substrate(below);
        return ground == "stone" || ground == "deepslate" || ground == "diorite" || ground == "granite" ||
               ground == "andesite" || ground == "tuff";
    }
    if (!detail::holds_water_fluid(state)) return false;
    const auto above = ctx.block(site.relative(contracts::Direction::up));
    if (above.is_unloaded() || detail::is_conductor(above) || is_lava(above)) return false;
    if (category == Category::axolotls) return substrate(below) == "clay";
    if (category == Category::underground) return site.y <= sea - 33 && !ctx.light(site);
    return site.y <= sea && site.y >= sea - 13 && detail::holds_water_fluid(below) && above.is(BlockType::water);
}

std::optional<Category> habitat(EntityKind kind) {
    switch (kind) {
    case EntityKind::bat: return Category::ambient;
    case EntityKind::axolotl: return Category::axolotls;
    case EntityKind::glow_squid: return Category::underground;
    case EntityKind::squid: case EntityKind::dolphin: return Category::aquatic;
    default: return {};
    }
}

// These four categories share collision and potential checks with ambient
// fish, but exhausting one cap must not prevent an unrelated group.
void wild_school(RuleContext& ctx, BlockPos spawn, int sea, std::span<const Presence> players,
                 std::span<const ChunkPos> ticking, ChunkPos chunk, Category category, Census& cap, Census& common) {
    if (cap.full() || !cap.open(chunk)) return;
    const int x = chunk.x * 16 + ctx.random_int(16), z = chunk.z * 16 + ctx.random_int(16);
    const auto top = ctx.column_top(x, z);
    const auto bottom = ctx.world().min_y;
    if (!top || *top <= bottom) return;
    const int y = bottom + ctx.random_int(*top - bottom + 2);
    const BlockPos source{x, y, z};
    if (y <= bottom || !ctx.world().contains_y(y + 1) || detail::is_conductor(ctx.block(source))) return;
    for (int pass = 0; pass < 3 && !cap.full(); ++pass) {
        auto site = source;
        std::optional<EntityKind> species;
        int attempts = 1 + ctx.random_int(4);
        int count{};
        for (int i = 0; i < attempts && count < 4; ++i) {
            site.x += ctx.random_int(6);
            site.x -= ctx.random_int(6);
            site.z += ctx.random_int(6);
            site.z -= ctx.random_int(6);
            const Vec3 feet{site.x + .5, double(y), site.z + .5};
            const auto owner = contracts::chunk_of(site);
            if (!std::ranges::binary_search(ticking, owner) || !cap.open(owner) ||
                !natural_range(ctx, players, spawn, feet) || !nearest_player(players, feet, 128.)) continue;
            const auto* table = ctx.biome_population(ctx.biome_at(site));
            const auto* pool = population(ctx, site, category, table);
            if (!pool || !pool->total) continue;
            if (!species) {
                const auto* selected = choose(ctx, *pool);
                if (!selected || !selected->kind || habitat(*selected->kind) != category) break;
                species = selected->kind;
                attempts = group_attempts(ctx, *selected);
            }
            if (!pool->permits(*species) || !aquatic_site(ctx, site, category, sea)) continue;
            if (category == Category::ambient && ctx.light(site) > ctx.random_int(4)) continue;
            const auto* shape = entity_descriptor(*species);
            const auto box = physics::box_at(feet, shape->width, shape->height);
            if (!fits(ctx, site, box) || std::ranges::any_of(common.occupied, [&](const auto& b) { return box.intersects(b); }) ||
                !ctx.can_spawn_linked(1) || !common.potential.reserve(site, *species, table)) continue;
            Entity body{*species};
            body.position = feet;
            detail::prepare_hostile_mob(ctx, body);
            auto& m = body.mob();
            m.yaw = m.head_yaw = ctx.random_float() * 360.f;
            if (*species == EntityKind::axolotl && count >= 2) m.edit_equipped().profile.age = -24000;
            const auto id = ctx.spawn_entity(body);
            detail::record_spawn(ctx, id, *ctx.peek_entity(id));
            cap.add(owner);
            common.occupied.push_back(box);
            if (++count == 4) return;
        }
    }
}

int group_size(RuleContext& ctx, EntityKind kind) {
    if (kind == EntityKind::pufferfish) return 1 + ctx.random_int(3);
    return kind == EntityKind::salmon ? salmon_limit : burst_limit;
}

bool school(RuleContext& ctx, BlockPos source, BlockPos spawn, std::span<const Presence> players,
            std::span<const ChunkPos> ticking, Census& census, std::int32_t sea, int& remaining,
            int& salmon_left, bool dry) {
    BlockPos site = source;
    std::optional<EntityKind> kind;
    int attempts = 1 + ctx.random_int(4);
    std::array<Vec3, burst_limit> accepted{};
    int count{};
    for (int i = 0; i < attempts && count < remaining; ++i) {
        site = ctx.random_draws([site](LevelRandom& random) mutable {
            site.x += random.next_int(6);
            site.x -= random.next_int(6);
            site.z += random.next_int(6);
            site.z -= random.next_int(6);
            return site;
        });
        // Both population sources require water. Keep the walk and its
        // draws, but reject dry sites before searching players and biomes.
        if (dry || !water(ctx, site)) continue;
        const auto chunk = contracts::chunk_of(site);
        const Vec3 feet{site.x + .5, static_cast<double>(site.y), site.z + .5};
        if (!std::ranges::binary_search(ticking, chunk) || !census.open(chunk) ||
            !natural_range(ctx, players, spawn, feet) || !nearest_player(players, feet, 64.)) continue;
        const auto biome = ctx.biome_at(site);
        const auto habitat = fish_habitat(biome);
        const auto* table = ctx.biome_population(biome);
        if (const auto* pool = population(ctx, site, Category::fish, table)) {
            if (!pool->total) continue;
            if (!kind) {
                const auto* selected = choose(ctx, *pool);
                if (!selected || !selected->kind || fish_species(*selected->kind) == contracts::FishSpecies::none)
                    return true;
                kind = selected->kind;
                attempts = group_attempts(ctx, *selected);
            }
            const bool cave = *kind == EntityKind::tropical_fish && habitat.cave;
            if (!pool->permits(*kind) || (!cave && (site.y > sea || site.y + 13 < sea))) continue;
        } else {
            if (!habitat.admits(site.y, sea)) continue;
            if (!kind) {
                kind = habitat.draw(ctx.random_int(habitat.total()));
                attempts = group_size(ctx, *kind);
            }
            if (!habitat.permits(*kind)) continue;
        }
        if (*kind == EntityKind::salmon && count >= salmon_left) break;
        FishPayload largest;
        if (*kind == EntityKind::salmon) largest.variant = 2;
        const auto shape = fish::dimensions(*kind, largest);
        const auto box = physics::box_at(feet, shape.width, shape.height);
        if (!fits(ctx, site, box) || std::ranges::any_of(census.occupied,
                [&](const auto& other) { return box.intersects(other); })) continue;
        if (!census.potential.reserve(site, *kind, table)) continue;
        accepted[count++] = feet;
        census.occupied.push_back(box);
    }
    if (!count) return true;
    if (!ctx.can_spawn_linked(static_cast<unsigned>(count))) return false;
    EntityId leader{};
    std::int32_t pattern{};
    for (int i = 0; i < count; ++i) {
        Entity body{*kind};
        body.position = accepted[i];
        auto& f = body.fish();
        f.variant = pattern;
        detail::prepare_fish(ctx, body, i && *kind == EntityKind::tropical_fish ? 0 : UINT32_MAX);
        // Natural fish in 769 retained both 0.085 drop chance lists.
        f.zero_chances = false;
        f.yaw = f.head_yaw = 360.f * ctx.random_float();
        f.activity.leader = leader;
        const auto id = ctx.spawn_entity(body);
        if (!i && *kind != EntityKind::pufferfish) {
            leader = id;
            if (*kind == EntityKind::tropical_fish) pattern = f.variant;
        }
        detail::record_spawn(ctx, id, *ctx.peek_entity(id));
        census.add(contracts::chunk_of(contracts::block_of(body.position)));
    }
    remaining -= count;
    if (*kind == EntityKind::salmon) salmon_left -= count;
    return true;
}
} // namespace

void spawn_fish(RuleContext& ctx, BlockPos spawn, std::int32_t sea, std::vector<ChunkPos> ticking,
                std::span<const BlockState> layers) {
    if (ctx.dimension() != contracts::DimensionId::overworld || ctx.bundle().rules->id != contracts::portal_rules ||
        ticking.empty() || !ctx.final_ids() || !ctx.now() || !ctx.game_rule("doMobSpawning")) return;
    const auto players = ctx.presences();
    Census census(players, per_player);
    Census air(players, 15), cave(players, 5), rivers(players, 5), dark(players, 5);
    if (census.full()) return;
    // A walk may leave the area, but only a ticking site can succeed.
    // Dry layers rule out every school there. Keep the population limits
    // and the original calls to random_int and random_draws in either case.
    const bool dry = !layers.empty() && std::ranges::none_of(layers, detail::holds_water_fluid);
    const auto group = [&](Category type) -> Census& {
        if (type == Category::ambient) return air;
        if (type == Category::underground) return dark;
        return type == Category::axolotls ? cave : rivers;
    };
    constexpr auto edge = contracts::world_border;
    for (auto id : ctx.entities_in_cells({-edge, INT32_MIN, -edge}, {edge - 1, INT32_MAX, edge - 1})) {
        const auto* body = ctx.peek_entity(id);
        if (!body) continue;
        if (counts_as_water_ambient(*body)) {
            census.add(contracts::chunk_of(contracts::block_of(body->position)));
        }
        if (dry) continue;
        census.potential.observe(ctx, *body);
        if (const auto type = habitat(body->kind); type && body->mob().health && !body->mob().persistent &&
            !body->animal_display().persistent && !(body->kind == EntityKind::axolotl &&
             contracts::wildlife::as<contracts::wildlife::Axolotl>(body->mob().equipped().profile).from_bucket))
            group(*type).add(contracts::chunk_of(contracts::block_of(body->position)));
        if (body->fish_family() || habitat(body->kind) || blocks_monster_spawn(*body))
            census.occupied.push_back(detail::entity_box(*body));
    }
    std::ranges::sort(ticking);
    const auto order = random_tick_order(ticking);
    // The other categories run only with a spatial population table.
    if (!dry) for (const auto chunk : order) {
        const BlockPos sample{chunk.x * 16 + 8, sea, chunk.z * 16 + 8};
        const auto* table = ctx.biome_population(ctx.biome_at(sample));
        if (!table) continue;
        for (auto type : {Category::ambient, Category::axolotls, Category::underground, Category::aquatic})
            wild_school(ctx, spawn, sea, players, ticking, chunk, type, group(type), census);
    }
    if (census.full()) return;
    const auto bottom = ctx.world().min_y;
    for (const auto chunk : order) {
        if (!census.open(chunk)) continue;
        const auto x = chunk.x * 16 + ctx.random_int(16);
        const auto z = chunk.z * 16 + ctx.random_int(16);
        const auto top = dry ? std::optional{bottom + static_cast<int>(layers.size()) - 1} : ctx.column_top(x, z);
        if (!top || *top <= bottom) continue;
        const auto y = bottom + ctx.random_int(*top - bottom + 2);
        const BlockPos source{x, y, z};
        if (y <= bottom || !ctx.world().contains_y(y + 1)) continue;
        const auto state = dry ? (y > *top ? blocks::air() : layers[y - bottom]) : ctx.block(source);
        if (detail::is_conductor(state)) continue;
        // One origin can retry placement. In both sets of tank
        // cohorts, salmon at that height stopped at five.
        int remaining = burst_limit, salmon_left = salmon_limit;
        for (int pack = 0; pack < 3 && remaining; ++pack)
            if (!school(ctx, source, spawn, players, ticking, census, sea, remaining, salmon_left, dry)) return;
    }
}

} // namespace circuit::gameplay::spawning

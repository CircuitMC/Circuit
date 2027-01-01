// SPDX-License-Identifier: AGPL-3.0-only
#include "regional_difficulty.hpp"
#include "monster_spawn.hpp"
#include "patrol_captain.hpp"
#include "village_range.hpp"
#include <circuit/gameplay/light.hpp>
#include "creeper.hpp"
#include "internal.hpp"
#include "monster_habitat.hpp"
#include "zombie.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::spawning {
namespace {

constexpr std::size_t per_player = 70;
constexpr int max_group = 4;

bool guardian_cover(RuleContext& ctx, BlockPos p, int sea) {
    if (!ctx.random_int(20)) return true;
    const auto level = std::min(ctx.world().min_y + ctx.world().height - 1, std::max(p.y, sea));
    if (ctx.sky_light({p.x,level,p.z}) < 15) return true;
    for (++p.y; p.y < level; ++p.y)
        if (detail::is_conductor(ctx.block(p))) return true;
    return false;
}

bool light_permits(RuleContext& ctx, BlockPos p, int darken) {
    const auto sky = ctx.sky_light(p);
    const auto sky_draw = ctx.random_int(32);
    if (sky_draw < sky) return false;
    const auto block = ctx.block_light(p);
    if (block) return false;
    return dark_enough(block, sky, darken, sky_draw, ctx.random_int(8));
}

bool slime_site(RuleContext& ctx, std::uint64_t seed, std::string_view biome, BlockPos p, int darken) {
    if (p.y < 40) return slime_chunk(seed, contracts::chunk_of(p)) && ctx.random_int(10) == 0;
    if (p.y < 51 || p.y > 69 || (biome != "minecraft:swamp" && biome != "minecraft:mangrove_swamp"))
        return false;
    const auto moon = gameplay::detail::moon_brightness(ctx.sky().day_time);
    if (ctx.random_float() >= .5f || ctx.random_float() >= moon) return false;
    const int brightness = std::max<int>(ctx.block_light(p), ctx.sky_light(p) - darken);
    return brightness <= ctx.random_int(8);
}

BlockPos shift(RuleContext& ctx, BlockPos pos) {
    return ctx.random_draws([pos](LevelRandom& random) mutable {
        pos.x += random.next_int(6);
        pos.x -= random.next_int(6);
        pos.z += random.next_int(6);
        pos.z -= random.next_int(6);
        return pos;
    });
}

// Insomnia is a separate overworld pass. It does not depend on the
// ordinary hostile cap, and cannot inspect a partially resumed column.
void insomnia(RuleContext& ctx, std::uint16_t& delay, std::span<const Presence> players,
              std::span<const ChunkPos> ticking, std::uint64_t seed, int sea, bool storm) {
    if (ctx.dimension() != contracts::DimensionId::overworld || !ctx.game_rule("doInsomnia")) return;
    if (delay && --delay) return;
    LevelRandom r(static_cast<std::int64_t>(seed ^ 0x666c69676874ULL ^ (ctx.now() * 0xd1b54a32d192ed03ULL)));
    delay = static_cast<std::uint16_t>(20 * (60 + r.next_int(60)));
    const auto sky = ctx.sky();
    if (!storm && sky.darken < 5) return;
    for (const auto& player : players) {
        if (player.spectator) continue;
        const auto* inv = ctx.peek_player(player.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->awaiting_credits ||
            inv->avatar->dimension != ctx.dimension() || inv->avatar->position != player.position) continue;
        const auto age = inv->statistics.get(contracts::StatisticKind::custom, "minecraft:time_since_rest");
        if (age <= 72000) continue;
        const auto start = contracts::block_of(player.position);
        if (start.y < sea || !ctx.world().contains_y(start.y) ||
            std::ranges::find(ticking, contracts::chunk_of(start)) == ticking.end() || ctx.sky_light(start) != 15) continue;
        const auto risk = detail::regional_difficulty(ctx.difficulty(), sky.day_time,
                                                    ctx.inhabited_time(contracts::chunk_of(start)));
        if (risk <= 3.f * r.next_float() || r.next_int(age) < 72000) continue;
        BlockPos site{start.x + r.next_int(21) - 10, start.y + 20 + r.next_int(15), start.z};
        const auto spread = 10 - std::abs(site.x - start.x);
        site.z += r.next_int(2 * spread + 1) - spread;
        if (!contracts::within_border(site) || !ctx.world().contains_y(site.y) ||
            std::ranges::find(ticking, contracts::chunk_of(site)) == ticking.end() || !ctx.block(site).is_air()) continue;
        const auto group = 1 + r.next_int(1 + ctx.difficulty());
        if (!ctx.can_spawn_linked(static_cast<unsigned>(group))) return;
        for (int i = 0; i < group; ++i) {
            Entity body{EntityKind::phantom};
            body.position = {site.x + .5, double(site.y), site.z + .5};
            detail::prepare_hostile_mob(ctx, body);
            auto& m = body.mob();
            auto& profile = m.edit_equipped().profile;
            std::get<contracts::PhantomData>(profile.data).anchor = site;
            m.yaw = m.head_yaw = 360.f * r.next_float();
            const auto id = ctx.spawn_entity(body);
            detail::record_spawn(ctx, id, *ctx.peek_entity(id));
        }
    }
}

// Moving the patrol timer does not advance the ordinary pack stream.
// A successful spawn still uses normal entity initialization.
void patrol(RuleContext& ctx, std::uint16_t& delay, std::span<const Presence> players,
            std::span<const ChunkPos> ticking, std::uint64_t seed) {
    if (ctx.dimension() != contracts::DimensionId::overworld || !ctx.game_rule("doPatrolSpawning")) return;
    if (delay && --delay) return;
    LevelRandom random(static_cast<std::int64_t>(seed ^ (ctx.now() * 0x9e3779b97f4a7c15ULL)));
    delay = static_cast<std::uint16_t>(12000 + random.next_int(1200));
    const auto sky = ctx.sky();
    if (sky.day_time < 120000 || sky.darken >= 4 || random.next_int(5) || players.empty()) return;
    const auto& player = players[random.next_int(static_cast<int>(players.size()))];
    if (player.spectator || !ctx.data() || ctx.data()->captain_banner.empty()) return;
    const auto start = contracts::block_of(player.position);
    if (detail::village::nearby(ctx, start, 2)) return;
    auto p = start;
    for (auto* value : {&p.x, &p.z}) {
        const auto delta = 24 + random.next_int(24);
        *value += random.next_int(2) ? delta : -delta;
    }
    if (!contracts::within_border(p) || !ctx.chunk_generation(contracts::chunk_of(p)) ||
        ctx.biome_at(p) == "minecraft:mushroom_fields") return;
    const auto size = 1 + static_cast<int>(std::ceil(detail::regional_difficulty(
        ctx.difficulty(), sky.day_time, ctx.inhabited_time(contracts::chunk_of(p)))));
    const auto route = detail::patrol_goal(p, random);
    std::vector<BlockPos> members;
    for (int i = 0; i < size; ++i) {
        if (i) {
            p.x += random.next_int(5);
            p.x -= random.next_int(5);
            p.z += random.next_int(5);
            p.z -= random.next_int(5);
        }
        if (contracts::within_border(p) && std::ranges::find(ticking, contracts::chunk_of(p)) != ticking.end()) {
            const auto top = ctx.column_top(p.x, p.z);
            if (top) {
                p.y = *top;
                while (p.y >= ctx.world().min_y && !motion_blocking_no_leaves(ctx.block(p))) --p.y;
                ++p.y;
                if (patrol_site(ctx, p)) members.push_back(p);
            }
        }
        if (members.empty()) return;
    }
    if (!ctx.can_spawn_linked(static_cast<unsigned>(members.size()))) return;
    for (std::size_t i = 0; i < members.size(); ++i) {
        Entity body{EntityKind::pillager};
        const auto pos = members[i];
        body.position = {pos.x + .5, static_cast<double>(pos.y), pos.z + .5};
        detail::prepare_hostile_mob(ctx, body);
        if (!i && !detail::lead_patrol(body, ctx.data())) return;
        auto& role = std::get<contracts::RaiderData>(body.mob().edit_equipped().profile.data);
        role.patrolling = role.can_join = true;
        role.patrol = route;
        auto& m = body.hostile_mob();
        m.yaw = m.head_yaw = random.next_float() * 360.f;
        const auto id = ctx.spawn_entity(body);
        detail::record_spawn(ctx, id, *ctx.peek_entity(id));
    }
}

void place_group(RuleContext& ctx, Census& census, EntityKind kind, std::span<const Vec3> group) {
    bool baby{};
    for (std::size_t i = 0; i < group.size(); ++i) {
        Entity body{kind};
        body.position = group[i];
        if (body.has_ground_body()) {
            detail::prepare_hostile_mob(ctx, body);
            if (kind == EntityKind::pillager) {
                auto random = detail::own_random(body);
                if (random.next_float() < .06f) (void)detail::lead_patrol(body, ctx.data());
                detail::keep_random(body, random);
            }
            auto& c = body.hostile_mob();
            c.yaw = c.head_yaw = 360.f * ctx.random_float();
        } else {
            detail::prepare_undead(ctx, body);
            if (body.zombie_family()) {
                if (!i) baby = body.zombie().baby;
                else body.zombie().baby = baby;
            }
            auto& mob = body.undead();
            mob.yaw = mob.head_yaw = 360.f * ctx.random_float();
        }
        const auto id = ctx.spawn_entity(body);
        detail::record_spawn(ctx, id, *ctx.peek_entity(id));
        census.add(contracts::chunk_of(contracts::block_of(body.position)));
    }
}

// The first free cell above the ground, or nothing outside loaded columns.
std::optional<BlockPos> surface(RuleContext& ctx, std::span<const ChunkPos> ticking, BlockPos p) {
    if (!contracts::within_border(p) || std::ranges::find(ticking, contracts::chunk_of(p)) == ticking.end()) return {};
    const auto top = ctx.column_top(p.x, p.z);
    if (!top) return {};
    p.y = *top;
    while (p.y >= ctx.world().min_y && !motion_blocking_no_leaves(ctx.block(p))) --p.y;
    ++p.y;
    if (p.y <= ctx.world().min_y || !ctx.world().contains_y(p.y + 1)) return {};
    return p;
}

// A place on the surface up to 8 blocks from the spot, inside the village and
// fit for a zombie. Other bodies and the distance to players do not matter.
std::optional<BlockPos> siege_site(RuleContext& ctx, LevelRandom& random, std::span<const ChunkPos> ticking, BlockPos spot, int darken) {
    for (int i = 0; i < 10; ++i) {
        const int x = spot.x + random.next_int(16) - 8, z = spot.z + random.next_int(16) - 8;
        const auto site = surface(ctx, ticking, {x, spot.y, z});
        if (site && detail::village::nearby(ctx, *site) && monster_site(ctx, EntityKind::zombie, *site, {}) &&
            light_permits(ctx, *site, darken)) return site;
    }
    return {};
}

// minecraft.wiki "Zombie siege", which agrees with both official servers in
// 120 nights each (siegeB: 7 and 11 sieges of 14 to 20 zombies, but for one
// of 11 at the edge): decided at tick 18000 with a chance of 1 in 10, begun
// by a player in a village 32 blocks from them, then 20 attempts, one every
// third tick. After a siege there is no other before daylight (siegeA).
void besiege(RuleContext& ctx, SiegeState& s, std::span<const Presence> players, std::span<const ChunkPos> ticking,
             std::uint64_t seed, int darken) {
    using enum SiegeState::Stage;
    if (s.stage == none) return;
    LevelRandom random(static_cast<std::int64_t>(seed ^ 0x7369656765ULL ^ (ctx.now() * 0x9fb21c651e98df25ULL)));
    if (s.stage == decided) {
        for (const auto& player : players) {
            const auto start = contracts::block_of(player.position);
            if (player.spectator || !detail::village::nearby(ctx, start) || ctx.biome_at(start) == "minecraft:mushroom_fields") continue;
            for (int i = 0; i < 10 && s.stage == decided; ++i) {
                const auto angle = random.next_float() * 2 * std::numbers::pi;
                const BlockPos spot{start.x + static_cast<int>(std::floor(std::cos(angle) * 32)), start.y,
                                    start.z + static_cast<int>(std::floor(std::sin(angle) * 32))};
                if (contracts::within_border(spot) && ctx.world().contains_y(spot.y) &&
                    siege_site(ctx, random, ticking, spot, darken)) s = {spot, SiegeState::attempts, 0, begun};
            }
            if (s.stage == begun) break;
        }
    }
    if (!s.left) return;
    if (s.delay) {
        --s.delay;
        return;
    }
    const auto spot = s.spot;
    s.delay = SiegeState::spacing;
    if (!--s.left) s = {.stage = begun};
    const auto site = siege_site(ctx, random, ticking, spot, darken);
    if (!site || !ctx.can_spawn_linked(1)) return;
    const Vec3 feet{site->x + .5, static_cast<double>(site->y), site->z + .5};
    Census census(players, per_player);
    place_group(ctx, census, EntityKind::zombie, std::span(&feet, 1));
}

// Random choices use Circuit's recorded level stream. Reserve the entire
// accepted group before the first identity is allocated.
bool try_pack(RuleContext& ctx, BlockPos source, BlockPos spawn, std::span<const Presence> players,
              const std::vector<ChunkPos>& ticking, Census& census, int darken, int sea_level,
              std::uint64_t seed, int& remaining) {
    auto site = source;
    auto attempts = static_cast<int>(std::ceil(ctx.random_float() * max_group));
    std::array<Vec3, max_group> group{};
    std::optional<EntityKind> kind;
    int count{};
    for (int i = 0; i < attempts && count < remaining; ++i) {
        site = shift(ctx, site);
        const Vec3 feet{site.x + .5, static_cast<double>(site.y), site.z + .5};
        const auto chunk = contracts::chunk_of(site);
        if (!std::ranges::binary_search(ticking, chunk) || !census.open(chunk) || !natural_range(ctx, players, spawn, feet))
            continue;
        const auto biome = ctx.biome_at(site);
        const auto* table = ctx.biome_population(biome);
        const auto* pool = ctx.structure_population(site, BiomePopulation::Category::monster);
        if (!pool && table) pool = &table->pool(BiomePopulation::Category::monster);
        const bool nether = ctx.dimension() == contracts::DimensionId::the_nether;
        // Only installed populations can select creatures outside the Overworld.
        if (ctx.dimension() != contracts::DimensionId::overworld && !pool) continue;
        auto habitat = monsters(biome);
        if (pool) {
            if (!kind) {
                const auto* selected = choose(ctx, *pool);
                if (!selected || !selected->kind) return true;
                kind = selected->kind;
                attempts = group_attempts(ctx, *selected);
            }
            if (!pool->permits(*kind)) continue;
            habitat.drowned = *kind == EntityKind::drowned;
        } else {
            if (!kind) {
                if (!habitat.total) return true;
                const int roll = ctx.random_int(habitat.total);
                kind = habitat.draw(roll);
                if (!kind) return true;
                attempts = *kind == EntityKind::drowned || *kind == EntityKind::enderman ||
                           *kind == EntityKind::witch || *kind == EntityKind::zombie_villager ||
                           (habitat.lone_slime && roll == habitat.total - 1) ? 1 : max_group;
            }
            if (!habitat.permits(*kind)) continue;
        }
        const bool wet = *kind == EntityKind::drowned;
        if (wet && !habitat.underwater_height(site.y, sea_level)) continue;
        if (!monster_site(ctx, *kind, site, census.occupied)) continue;
        if (*kind == EntityKind::ghast && !ghast_attempt(ctx)) continue;
        if (*kind == EntityKind::guardian) {
            if (!guardian_cover(ctx, site, sea_level)) continue;
        } else if (*kind == EntityKind::slime) {
            if (!slime_site(ctx, seed, biome, site, darken)) continue;
        } else if (!nether && *kind != EntityKind::pillager && !light_permits(ctx, site, darken)) continue;
        if (wet && ctx.random_int(habitat.underwater_odds())) continue;
        if (!census.potential.reserve(site, *kind, table)) continue;
        group[count++] = feet;
        const auto* shape = entity_descriptor(*kind);
        census.occupied.push_back(physics::box_at(feet, shape->width, shape->height));
    }
    if (!count) return true;
    if (!ctx.can_spawn_linked(static_cast<unsigned>(count))) return false;
    place_group(ctx, census, *kind, std::span(group).first(static_cast<std::size_t>(count)));
    remaining -= count;
    return true;
}

} // namespace

bool reinforcement_site(RuleContext& ctx, EntityKind kind, BlockPos p) {
    if (!contracts::within_border(p) || p.y <= ctx.world().min_y || !ctx.world().contains_y(p.y + 1) ||
        !ctx.chunk_generation(contracts::chunk_of(p)) ||
        !monster_floor(ctx.block(p.relative(Direction::down)), ctx.bundle().schema.content_release)) return false;
    if (kind == EntityKind::husk && ctx.sky_light(p) < 15) return false;
    if (kind != EntityKind::zombified_piglin && !light_permits(ctx, p, ctx.sky().darken)) return false;
    const Vec3 feet{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
    if (ctx.nearest_player(feet, 7.)) return false;
    const auto* shape = entity_descriptor(kind);
    const auto box = physics::box_at(feet, shape->width, shape->height);
    return spawn_space(ctx, box, false) &&
        !ctx.count_in_cells({p.x - 2, p.y - 3, p.z - 2}, {p.x + 2, p.y + 2, p.z + 2}, 1, [&](const Entity& e) {
            return blocks_monster_spawn(e) && detail::entity_box(e).intersects(box);
        });
}

void decide_siege(RuleContext& ctx, SiegeState& s, std::uint64_t seed) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.now() || !ctx.game_rule("doMobSpawning")) return;
    const auto sky = ctx.sky();
    if (!ctx.difficulty() || sky.darken < 4) {
        s = {};
        return;
    }
    if (s.stage != SiegeState::Stage::none || sky.day_time % 24000 != 18000) return;
    LevelRandom random(static_cast<std::int64_t>(seed ^ 0x6d69646e69676874ULL ^ (ctx.now() * 0x9fb21c651e98df25ULL)));
    if (!random.next_int(10)) s.stage = SiegeState::Stage::decided;
}

void spawn_monsters(RuleContext& ctx, BlockPos spawn, std::int32_t sea_level, const Weather& weather,
                    std::vector<ChunkPos> ticking, std::uint64_t seed, std::uint16_t* patrol_delay,
                    std::uint16_t* insomnia_delay, SiegeState* siege) {
    if ((ctx.dimension() != contracts::DimensionId::overworld && ctx.dimension() != contracts::DimensionId::the_nether &&
         ctx.dimension() != contracts::DimensionId::the_end) ||
        ctx.bundle().rules->id != contracts::portal_rules ||
        ticking.empty() || !ctx.final_ids() || !ctx.now() || !ctx.difficulty() || !ctx.game_rule("doMobSpawning")) return;
    const auto players = ctx.presences();
    if (insomnia_delay) insomnia(ctx, *insomnia_delay, players, ticking, seed, sea_level,
                                 weather.thunder_level * weather.rain_level > .9f);
    if (patrol_delay) patrol(ctx, *patrol_delay, players, ticking, seed);
    const auto darken = weather.thunder_level * weather.rain_level > .9f ? 10 : ctx.sky().darken;
    if (siege && ctx.dimension() == contracts::DimensionId::overworld)
        besiege(ctx, *siege, players, ticking, seed, darken);
    Census census(players, per_player);
    if (census.full()) return;
    constexpr auto edge = contracts::world_border;
    for (const auto id : ctx.entities_in_cells({-edge, INT32_MIN, -edge}, {edge - 1, INT32_MAX, edge - 1})) {
        const auto* body = ctx.peek_entity(id);
        if (!body) continue;
        census.potential.observe(ctx, *body);
        if (counts_as_monster(*body)) {
            census.add(contracts::chunk_of(contracts::block_of(body->position)));
            if (census.full()) return;
        }
        if (blocks_monster_spawn(*body)) census.occupied.push_back(detail::entity_box(*body));
    }

    std::ranges::sort(ticking);
    const auto order = random_tick_order(ticking);
    // Both releases admit the whole pass from its opening world
    // count. A 101/102 trial produced twelve monsters in one turn.
    // New groups still close the nearby players' local windows.
    for (const auto chunk : order) {
        if (!census.open(chunk)) continue;
        const auto x = chunk.x * 16 + ctx.random_int(16);
        const auto z = chunk.z * 16 + ctx.random_int(16);
        const auto top = ctx.column_top(x, z);
        const auto bottom = ctx.world().min_y;
        if (!top || *top < bottom) continue;
        const auto y = bottom + ctx.random_int(*top - bottom + 2);
        if (y <= bottom || !ctx.world().contains_y(y + 1)) continue;
        const BlockPos source{x, y, z};
        if (detail::is_conductor(ctx.block(source))) continue;
        int remaining = max_group;
        for (int pack = 0; pack < 3 && remaining; ++pack)
            if (!try_pack(ctx, source, spawn, players, ticking, census, darken, sea_level, seed, remaining)) return;
    }
}

} // namespace circuit::gameplay::spawning

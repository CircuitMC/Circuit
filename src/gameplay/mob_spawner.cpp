// SPDX-License-Identifier: AGPL-3.0-only
#include "mob_spawner.hpp"
#include "creeper.hpp"
#include "fish_spawn.hpp"
#include "internal.hpp"
#include "monster_habitat.hpp"
#include "zombie.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/fish.hpp>
#include <algorithm>

namespace circuit::gameplay::animal {
namespace {

bool fish_site(RuleContext& ctx, EntityKind kind, BlockPos p) {
    // The noise settings of both releases put the sea of the Nether at 32
    // and that of the End at 0. Overworld generators choose their own.
    const auto level = ctx.dimension();
    const auto sea = level == contracts::DimensionId::the_nether ? 32 :
                     level == contracts::DimensionId::the_end ? 0 : ctx.overworld_sea_level();
    const bool lush = kind == EntityKind::tropical_fish && ctx.biome_at(p) == "minecraft:lush_caves";
    if (!lush && (p.y > sea || static_cast<std::int64_t>(sea) - p.y > 13)) return false;
    // The cage probes required water on all three levels. In particular
    // the air above a shallow pool cannot substitute for its top layer.
    using enum contracts::Direction;
    return ctx.world().contains_y(p.y - 1) && ctx.world().contains_y(p.y + 1) &&
           detail::holds_water_fluid(ctx.block(p.relative(down))) &&
           detail::holds_water_fluid(ctx.block(p)) && ctx.block(p.relative(up)).is(BlockType::water);
}

bool hostile_site(RuleContext& ctx, EntityKind kind, BlockPos p) {
    if (!ctx.difficulty() || !ctx.spawn_light_ready(contracts::chunk_of(p))) return false;
    // These two species have no darkness or slime-chunk gate in a
    // cage. Keep the difficulty, collision and liquid checks.
    if (kind == EntityKind::slime || kind == EntityKind::magma_cube) return true;
    if (kind == EntityKind::ghast) return spawning::ghast_attempt(ctx);
    // Both releases also accept these in full daylight.
    if (kind == EntityKind::hoglin || kind == EntityKind::shulker || kind == EntityKind::phantom ||
        kind == EntityKind::snow_golem) return true;
    const auto sky = ctx.sky_light(p);
    const auto block = ctx.block_light(p);
    const auto weather = ctx.sky();
    if (kind == EntityKind::pillager) return block <= 8;
    if (kind == EntityKind::blaze || kind == EntityKind::endermite || kind == EntityKind::zombified_piglin ||
        kind == EntityKind::silverfish || kind == EntityKind::piglin || kind == EntityKind::piglin_brute ||
        kind == EntityKind::zoglin || kind == EntityKind::breeze)
        return block < 12 && sky - weather.darken < 12;
    // The limits of the other monsters belong to the dimension type. The
    // Nether has no sky and admits block light seven without a draw.
    if (ctx.dimension() == contracts::DimensionId::the_nether) return block <= 7;
    if (block != 0) return false;
    const auto sky_draw = ctx.random_int(32);
    if (sky_draw < sky) return false;
    const int darken = weather.thundering ? 10 : weather.darken;
    return spawning::dark_enough(block, sky, darken, sky_draw, ctx.random_int(8));
}

} // namespace

bool cat_ground(RuleContext& ctx, BlockPos feet) {
    if (feet.y == ctx.world().min_y || !ctx.spawn_light_ready(contracts::chunk_of(feet))) return false;
    const auto state = physics::registry_state_of(ctx.block(feet.relative(contracts::Direction::down)));
    if (!state) return false;
    const auto block = registry::block_of(*state);
    return block && registry::game_name(*block) == "grass_block" && ctx.light(feet) >= 9;
}

// Wolves need the light of a farm animal and a floor from the
// wolves_spawnable_on tag. Both releases have the same list.
static bool wolf_ground(RuleContext& ctx, BlockPos feet) {
    if (feet.y == ctx.world().min_y || !ctx.spawn_light_ready(contracts::chunk_of(feet))) return false;
    const auto state = physics::registry_state_of(ctx.block(feet.relative(contracts::Direction::down)));
    const auto block = state ? registry::block_of(*state) : std::nullopt;
    if (!block) return false;
    const auto name = registry::game_name(*block);
    return (name == "grass_block" || name == "snow" || name == "snow_block" || name == "coarse_dirt" || name == "podzol") &&
           ctx.light(feet) >= 9;
}

// The first cell above a strider that is not lava must be air. Its own cell
// can hold any fluid. Neither light nor difficulty matters.
static bool strider_space(RuleContext& ctx, BlockPos p) {
    do ++p.y; while (ctx.world().contains_y(p.y) && is_lava(ctx.block(p)));
    return !ctx.world().contains_y(p.y) || ctx.block(p).is_air();
}

bool place_caged_mob(RuleContext& ctx, EntityKind kind, Vec3 feet, std::vector<physics::Aabb>& occupied) {
    const auto cell = contracts::block_of(feet);
    if (!contracts::within_border(cell) || !ctx.world().contains_y(cell.y) ||
        !ctx.chunk_generation(contracts::chunk_of(cell))) return false;
    Entity actor{kind};
    actor.position = feet;
    const bool aquatic = actor.fish_family();
    const bool guard = kind == EntityKind::iron_golem;
    // Reserve the largest salmon before consuming the variation draw.
    if (kind == EntityKind::salmon) actor.fish().variant = 2;
    const auto box = detail::entity_box(actor);
    if (!spawning::spawn_space(ctx, box, aquatic || guard || kind == EntityKind::drowned || kind == EntityKind::strider) ||
        std::ranges::any_of(occupied, [&](const auto& other) { return box.intersects(other); }))
        return false;
    // A golem needs a supporting floor, even in a cage. Both releases
    // allow a shallow layer of water over it and accept Peaceful daylight.
    if (guard || kind == EntityKind::villager || equine(kind) || kind == EntityKind::camel) {
        const auto below = cell.relative(contracts::Direction::down);
        if (!ctx.world().contains_y(below.y) || !detail::face_sturdy(ctx.block(below), contracts::Direction::up))
            return false;
    } else if (kind == EntityKind::cat) {
        if (!cat_ground(ctx, cell)) return false;
    } else if (kind == EntityKind::wolf) {
        if (!wolf_ground(ctx, cell)) return false;
    } else if (kind == EntityKind::strider) {
        if (!strider_space(ctx, cell)) return false;
    } else if (kind != EntityKind::armor_stand && kind != EntityKind::allay &&
               (aquatic ? !fish_site(ctx, kind, cell) : !hostile_site(ctx, kind, cell))) return false;
    if (!ctx.can_spawn_linked(1)) return false;
    const auto yaw = 360.f * ctx.random_float();
    if (aquatic) {
        detail::prepare_fish(ctx, actor, UINT32_MAX);
        actor.fish().yaw = actor.fish().head_yaw = yaw;
    } else if (kind == EntityKind::endermite) {
        actor.endermite().yaw = actor.endermite().head_yaw = yaw;
        // Mites use an explicit launch stream, as on egg placement.
        const auto seed = ctx.random_draws([](LevelRandom& random) { return random.next_long(); });
        detail::keep_random(actor, LevelRandom{seed});
    } else if (actor.has_ground_body()) {
        detail::prepare_hostile_mob(ctx, actor);
        auto& mob = actor.hostile_mob();
        mob.yaw = mob.head_yaw = yaw;
    } else {
        detail::prepare_undead(ctx, actor);
        actor.undead().yaw = actor.undead().head_yaw = yaw;
    }
    const auto id = ctx.spawn_entity(actor);
    detail::record_spawn(ctx, id, *ctx.peek_entity(id));
    occupied.push_back(detail::entity_box(actor));
    return true;
}

} // namespace circuit::gameplay::animal

// SPDX-License-Identifier: AGPL-3.0-only
#include "snowman.hpp"
#include "animal_environment.hpp"
#include "creeper_hit.hpp"
#include "entity_bearing.hpp"
#include "focus.hpp"
#include "internal.hpp"
#include "precipitation.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::gameplay::detail::snowman {
using namespace contracts;
namespace {
bool melts(std::string_view biome) {
    // Shared snow_golem_melts tag in the two data packs.
    constexpr std::array<std::string_view, 12> hot{
        "minecraft:badlands", "minecraft:basalt_deltas", "minecraft:crimson_forest", "minecraft:desert",
        "minecraft:eroded_badlands", "minecraft:nether_wastes", "minecraft:savanna", "minecraft:savanna_plateau",
        "minecraft:soul_sand_valley", "minecraft:warped_forest", "minecraft:windswept_savanna", "minecraft:wooded_badlands"};
    return std::ranges::contains(hot, biome);
}

void shoot(RuleContext& ctx, Entity& actor, const focus::Target& prey) {
    const auto p = actor.position;
    const Vec3 start{p.x, p.y + 1.7f - .1f, p.z};
    const auto x = prey.feet.x - p.x, z = prey.feet.z - p.z;
    const auto y = prey.feet.y + prey.eyes - 1.1 - start.y + .2 * std::hypot(x, z);
    const auto length = std::hypot(x, y, z);
    if (length < 1.e-4 || actor.uuid == entity::Uuid{} || !entity_level(ctx, start.y) ||
        !ctx.final_ids() || !ctx.can_spawn_linked(1)) return;
    const auto thrower = actor.id;
    const bool silent = actor.mob().silent;
    auto random = own_random(actor);
    LevelRandom flight(random.next_long());
    const auto sample = [&](double d) {
        const auto first = flight.next_double();
        return (d / length + (first - flight.next_double()) * (.0172275 * 12.)) * 1.6f;
    };
    Entity ball{EntityKind::snowball};
    ball.position = start;
    ball.velocity = {sample(x), sample(y), sample(z)};
    ball.snowball().caster = actor.uuid;
    auto& shot = ball.snowball().thrown.emplace();
    shot.yaw = arrow_angle(ball.velocity.z, ball.velocity.x);
    shot.pitch = arrow_angle(std::hypot(ball.velocity.x, ball.velocity.z), ball.velocity.y);
    const auto pitch = .4f / (.8f + random.next_float() * .4f);
    keep_random(actor, random);
    keep_random(ball, flight);
    const auto fresh = ctx.spawn_entity(ball);
    record_spawn(ctx, fresh, ball);
    if (!silent) projectile_sound(ctx, TraceKind::snow_golem_shoot, thrower, p, pitch);
}
} // namespace

std::optional<Vec3> attack(RuleContext& ctx, Entity& actor) {
    auto& state = actor.mob().edit_equipped().aim.edit();
    auto random = own_random(actor);
    const bool search = !state.target[0] && !random.next_int(10);
    keep_random(actor, random);
    const auto target = focus::select(ctx, actor, state.target[0], 16., search);
    if (!target) {
        state = {};
        return {};
    }
    focus::look(actor, *target, 1.7f);
    if (target->identity != state.target[0]) {
        state.target[0] = target->identity;
        state.delay[0] = 20;
    }
    const bool close = target->square <= 100.;
    if (!state.delay[0] || !--state.delay[0]) {
        state.delay[0] = 20;
        if (close) shoot(ctx, actor, *target);
    }
    return close ? std::nullopt : std::optional{target->feet};
}

void trail(RuleContext& ctx, EntityId id) {
    const auto* actor = ctx.peek_entity(id);
    if (!actor || actor->mob().health <= 0) return;
    const auto feet = actor->position;
    const auto cell = block_of(feet);
    const bool wet = water_at(ctx, entity_box(*actor)).inside || climate::rain_at(ctx, cell);
    const bool hot = melts(ctx.biome_at(cell));
    if (wet) {
        namespace cue = contracts::animal_arrow_event;
        expose_hostile_mob(ctx, id, TraceKind::animal_environment_hurt, 1.f,
                           cue::environment_flags(cue::Environment::drown));
    }
    if (hot) animal::burn_creature(ctx, id);
    // Snow trails are independent of natural precipitation, the
    // accumulation gamerule and the current biome's temperature.
    if (!ctx.game_rule("mobGriefing")) return;
    const auto name = registry::find_block(ctx.bundle().schema.content_release, "snow");
    if (!name) return;
    const auto layer = BlockState::registered(registry::block(*name).default_state);
    // A block at the end of its move bears snow already (lift_kinds_a).
    const auto borne = [&](BlockPos p) {
        if (supported(layer, [&](BlockPos o) { return ctx.block({p.x + o.x, p.y + o.y, p.z + o.z}); },
                      ctx.bundle().schema.content_release, [&] { return ctx.light(p); })) return true;
        const auto under = p.relative(Direction::down);
        return ctx.world().contains_y(under.y) && ctx.block(under).is(BlockType::moving_piston) &&
               !as_settled(ctx, under).is(BlockType::honey_block) && // it does so by its name, which it has only at rest (carry_honey_a)
               supported(layer, [&](BlockPos o) { return as_settled(ctx, {p.x + o.x, p.y + o.y, p.z + o.z}); },
                         ctx.bundle().schema.content_release, [&] { return ctx.light(p); });
    };
    for (int i = 0; i < 4; ++i) {
        const auto p = block_of({feet.x + (i & 1 ? .25 : -.25), feet.y, feet.z + (i & 2 ? .25 : -.25)});
        if (within_border(p) && ctx.world().contains_y(p.y) && ctx.chunk_generation(chunk_of(p)) &&
            ctx.block(p).is_air() && borne(p)) set_block(ctx, p, layer);
    }
}

} // namespace circuit::gameplay::detail::snowman

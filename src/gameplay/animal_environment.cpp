// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_environment.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::animal {
namespace {

// Measured with the eyes anchor on each release. A calf and a chick
// both have an eye height distinct from half the adult's.
float eye_height(const Entity& e) {
    if (e.kind == EntityKind::endermite) return .13f;
    const bool baby = e.animal().timers.age < 0;
    switch (e.kind) {
    case EntityKind::cow: return baby ? .665f : 1.3f;
    case EntityKind::pig: return baby ? .3825f : .765f;
    case EntityKind::sheep: return baby ? .6175f : 1.235f;
    case EntityKind::chicken: return baby ? .2975f : .644f;
    default: throw std::logic_error("unknown creature eye height");
    }
}

template<class Test>
bool touching(RuleContext& ctx, const physics::Aabb& box, Test test, double inset = 0.) {
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    // Comparing the original minimum avoids rounding an exact edge
    // into the next cell when adding the cactus inset.
    const auto low = [&](double v) {
        const auto base = cell(v);
        return base + (v > base + (1. - inset));
    };
    for (auto y = low(box.min_y); y <= cell(box.max_y - inset); ++y) {
        if (!ctx.world().contains_y(y)) continue;
        for (auto x = low(box.min_x); x <= cell(box.max_x - inset); ++x)
            for (auto z = low(box.min_z); z <= cell(box.max_z - inset); ++z) {
                const BlockPos pos{x, y, z};
                if (!contracts::within_border(pos)) continue;
                const auto state = ctx.block(pos);
                if (!state.is_air() && !state.is_unloaded() && test(pos, state)) return true;
            }
    }
    return false;
}

bool named(BlockState state, std::string_view wanted) {
    if (!state.is(BlockType::other)) return false;
    const auto block = registry::block_of(state.registry_state());
    return block && registry::game_name(*block) == wanted;
}

bool hot_floor(RuleContext& ctx, const Entity& body, const physics::Aabb& box, Vec3 opening) {
    if (!body.on_ground) return false;
    const auto feet = body.position;
    const auto under = contracts::block_of({feet.x, feet.y - .2f, feet.z});
    if (!ctx.world().contains_y(under.y)) return false;
    const auto center = ctx.block(under);
    if (named(center, "magma_block")) return true;
    // Stationary NoAI bodies do not acquire a support at an edge.
    // A creature that has moved may instead stand on a neighboring cell.
    const bool held = body.kind == EntityKind::endermite ? body.endermite().traits.no_ai : body.animal().timers.no_ai;
    if (held || !physics::collision_boxes(center, ctx.bundle().schema.content_release).empty()) return false;
    const auto support = detail::supporting_block(ctx, box, feet, {feet.x - opening.x, feet.y - opening.y, feet.z - opening.z});
    if (!support || !contracts::within_border(*support)) return false;
    return named(ctx.block({support->x, under.y, support->z}), "magma_block");
}

bool suffocating(BlockState state) {
    const auto id = physics::registry_state_of(state);
    if (!id) return false;
    const auto name = registry::game_name(*registry::block_of(*id));
    // These full cubes allow breathing, including tinted and stained
    // glass. Several lower surfaces suffocate only inside their shape.
    if (name == "glass" || name.ends_with("_glass") || name.ends_with("_leaves") || name == "mangrove_roots")
        return false;
    return registry::collision(*id) == registry::Collision::full || name == "soul_sand" ||
           name == "farmland" || name == "dirt_path" || name == "mud";
}

bool in_wall(RuleContext& ctx, const Entity& e, Vec3 eye) {
    const float width = e.kind == EntityKind::endermite ? entity_descriptor(e.kind)->width :
        dimensions(*animal_species(e.kind), e.animal().timers.age)->width;
    // Side overlap starts above 1e-7 and the vertical reach ends
    // 4e-7 beyond each face, including for juveniles.
    const auto radius = static_cast<double>(width * .8f) * .5;
    const physics::Aabb region{eye.x - radius, eye.y - 5e-7, eye.z - radius,
                               eye.x + radius, eye.y + 5e-7, eye.z + radius};
    const auto band = region.deflate(1e-7);
    return touching(ctx, band, [&](BlockPos pos, BlockState state) {
        if (!suffocating(state)) return false;
        for (const auto& box : physics::collision_boxes(state, ctx.bundle().schema.content_release))
            if (band.intersects({pos.x + box.min_x, pos.y + box.min_y, pos.z + box.min_z,
                                 pos.x + box.max_x, pos.y + box.max_y, pos.z + box.max_z})) return true;
        return false;
    });
}

BlockState fluid(BlockState state) {
    if (!state.is(BlockType::water) && detail::holds_water_fluid(state)) return blocks::water_source();
    return state;
}

bool breathless(RuleContext& ctx, const Entity& e, Vec3 eye) {
    const auto cell = contracts::block_of(eye);
    if (!ctx.world().contains_y(cell.y)) return false;
    const auto state = ctx.block(cell);
    if (named(state, "bubble_column")) return false;
    const auto water = fluid(state);
    if (!water.is(BlockType::water)) return false;
    const auto above = ctx.world().contains_y(cell.y + 1)
        ? fluid(ctx.block(cell.relative(contracts::Direction::up))) : blocks::air();
    // Both releases round the sum, including the cell height, to float.
    if (eye.y >= static_cast<float>(cell.y) + fluid_height(water, above)) return false;
    static const auto breathing = effects::id("water_breathing").value(), conduit = effects::id("conduit_power").value();
    return std::ranges::none_of(e.animal_effects(), [](const auto& effect) {
        return effect.id == breathing || effect.id == conduit;
    });
}

auto& fire_time(auto& body) {
    return body.kind == EntityKind::endermite ? body.endermite().activity.arrow_fire : body.animal().timers.arrow_fire;
}

bool dead(const Entity& body) {
    return body.kind == EntityKind::endermite ? !body.endermite().health : body.animal().injury.dead(body.kind);
}

// A due pulse in the newer release precedes both breathing and water
// contact. A fatal pulse can insert drops, so reacquire the body.
void advance_fire(RuleContext& ctx, const Entity& body) {
    const auto fire = fire_time(body);
    if (!fire) return;
    const auto id = body.id;
    const bool wet = ctx.bundle().protocol == 769 && detail::water_at(ctx, detail::entity_box(body)).inside;
    fire_time(*ctx.entity(id)) = wet ? 0 : fire - 1;
    if (!wet && fire % 20 == 0) burn_creature(ctx, id);
}

} // namespace

void check_breathing(RuleContext& ctx, const Entity& initial) {
    const auto id = initial.id;
    if (initial.kind == EntityKind::endermite) {
        const auto& m = initial.endermite();
        const auto age = m.saved_lifetime();
        if (!ctx.difficulty() || age >= EndermitePayload::expires ||
            (age == EndermitePayload::expires - 1 && !m.traits.persistent && !initial.animal_display().persistent) ||
            initial.position.y < ctx.world().min_y - 64.) return;
    }
    advance_fire(ctx, initial);
    const auto& e = *ctx.peek_entity(id);
    if (dead(e)) return;

    const auto at = e.position;
    const Vec3 eye{at.x, at.y + eye_height(e), at.z};
    const bool blocked = in_wall(ctx, e, eye);
    const auto breath = damage::breathe(e.air, breathless(ctx, e, eye));
    if (breath.air != e.air) ctx.entity(id)->air = breath.air;
    // Suffocation precedes a simultaneous drowning pulse. The latter
    // still reaches observers even when the wall hit was lethal.
    if (blocked) hit_environment(ctx, id, contracts::animal_arrow_event::Environment::in_wall);
    if (!breath.drowns) return;
    ctx.record(TraceKind::creature_drown, contracts::block_of(at), id.value);
    hit_environment(ctx, id, contracts::animal_arrow_event::Environment::drown);
}

void check_floor(RuleContext& ctx, const Entity& body, Vec3 opening) {
    if (dead(body)) return;
    const auto box = detail::entity_box(body);
    if (ctx.bundle().protocol == 772 && fire_time(body) && detail::water_at(ctx, box).inside)
        fire_time(*ctx.entity(body.id)) = 0;
    using contracts::animal_arrow_event::Environment;
    if (touching(ctx, box, [](BlockPos, BlockState state) { return named(state, "cactus"); }, 1e-5))
        hit_environment(ctx, body.id, Environment::cactus);
    else if (hot_floor(ctx, body, box, opening)) hit_environment(ctx, body.id, Environment::hot_floor);
}

} // namespace circuit::gameplay::animal

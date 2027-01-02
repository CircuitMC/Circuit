// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/ground_mob.hpp>
#include "tread.hpp"
#include "animal_environment.hpp"
#include "mount.hpp"
#include "fish_hit.hpp"
#include "creeper_hit.hpp"
#include <bit>
#include "creature_sweep.hpp"
#include "internal.hpp"
#include "leash.hpp"
#include "precipitation.hpp"
#include "village_life.hpp"
#include "wither_rose.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/fish.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay {

namespace {
// Measured with the eyes anchor on each release. A calf and a chick
// both have an eye height distinct from half the adult's.
std::optional<float> natural_eye_height(const Entity& e) {
    if (e.fish_family()) return fish::dimensions(e.kind, e.fish()).eyes;
    if (e.kind == EntityKind::zombified_piglin) return e.zombie().baby ? .97f : 1.79f;
    if (e.zombie_family()) return static_cast<float>(e.zombie().eyes());
    if (e.slime_family() || equipped_kind(e.kind)) return ground_body(e).eyes / creature_size(e);
    if (const auto* profile = ground_mob_profile(e.kind)) return profile->eyes;
    if (e.skeleton_family()) return e.kind == EntityKind::wither_skeleton ? 2.1f : 1.74f;
    if (e.kind == EntityKind::endermite) return .13f;
    const bool baby = animal_species(e.kind) && e.animal().timers.age < 0;
    switch (e.kind) {
    case EntityKind::cow: return baby ? .665f : 1.3f;
    case EntityKind::pig: return baby ? .3825f : .765f;
    case EntityKind::sheep: return baby ? .6175f : 1.235f;
    case EntityKind::chicken: return baby ? .2975f : .644f;
    case EntityKind::arrow:
    case EntityKind::trident: return .13f;
    case EntityKind::primed_tnt: return .15f;
    case EntityKind::experience_orb:
    case EntityKind::area_effect_cloud: return .425f;
    case EntityKind::item:
    case EntityKind::snowball:
    case EntityKind::egg:
    case EntityKind::ender_pearl:
    case EntityKind::experience_bottle:
    case EntityKind::firework_rocket: return .2125f;
    default: return {};
    }
}

} // namespace

std::optional<float> entity_eye_height(const Entity& e) {
    auto eyes = natural_eye_height(e);
    if (const auto size = creature_size(e); eyes && size != 1.f) *eyes *= size;
    return eyes;
}

} // namespace circuit::gameplay

namespace circuit::gameplay::animal {
namespace {

float eye_height(const Entity& e) {
    // Keep the historical zombie-family sample for exposure and wall contact.
    if (e.zombie_family()) return static_cast<float>(e.zombie().eyes()) * creature_size(e);
    if (auto y = entity_eye_height(e)) return *y;
    throw std::logic_error("unknown creature eye height");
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

bool held_immobile(const Entity& body) {
    if (body.has_ground_body()) return body.hostile_mob().no_ai;
    if (body.undead_family()) return body.undead().no_ai;
    if (body.fish_family()) return body.fish().no_ai;
    return body.kind == EntityKind::endermite ? body.endermite().traits.no_ai : body.animal().timers.no_ai;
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
    const bool held = held_immobile(body);
    if (held || !physics::collision_boxes(center, ctx.bundle().schema.content_release).empty()) return false;
    const auto support = detail::supporting_block(ctx, box, feet, {feet.x - opening.x, feet.y - opening.y, feet.z - opening.z});
    if (!support || !contracts::within_border(*support)) return false;
    return named(ctx.block({support->x, under.y, support->z}), "magma_block");
}

} // namespace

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

namespace {
bool in_wall(RuleContext& ctx, const Entity& e, Vec3 eye) {
    const float size = creature_size(e);
    const float width = e.zombie_family() ? (e.zombie().baby ? .3f : .6f) * size :
        e.skeleton_family() || e.kind == EntityKind::creeper ? entity_descriptor(e.kind)->width * size :
        e.kind == EntityKind::endermite ? entity_descriptor(e.kind)->width * size :
        // Young, small and sized bodies overlap with their own width.
        e.has_ground_body() ? ground_body(e).width :
        dimensions(*animal_species(e.kind), e.animal().timers.age)->width * size;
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
    if (body.has_ground_body()) return body.hostile_mob().activity.arrow_fire;
    if (body.undead_family()) return body.undead().activity.arrow_fire;
    return body.kind == EntityKind::endermite ? body.endermite().activity.arrow_fire : body.animal().timers.arrow_fire;
}

bool dead(const Entity& body) {
    if (body.has_ground_body()) return !body.hostile_mob().health;
    if (body.undead_family()) return !body.undead().health;
    if (body.fish_family()) return !body.fish().health;
    return body.kind == EntityKind::endermite ? !body.endermite().health : body.animal().injury.dead(body.kind);
}

using contracts::animal_arrow_event::Environment;

void fire_flag(RuleContext& ctx, const Entity& body, contracts::cauldron_event::Action action) {
    ctx.record(TraceKind::cauldron_contact, contracts::block_of(body.position), body.id.value, 0,
               contracts::cauldron_event::payload(action, body.position));
}

void ignite(RuleContext& ctx, EntityId id, std::uint16_t ticks, bool deferred) {
    auto& body = *ctx.entity(id);
    if (body.fish_family()) {
        auto& fire = body.fish().fire; // idle at 0 or -1
        if (fire <= 0 && deferred) fire_flag(ctx, body, contracts::cauldron_event::Action::creature_ignited);
        fire = std::max(fire, static_cast<std::int16_t>(ticks));
        return;
    }
    auto& fire = fire_time(body);
    if (!fire && deferred) fire_flag(ctx, body, contracts::cauldron_event::Action::creature_ignited);
    fire = std::max(fire, ticks);
    note_ignition(body);
}

// A due pulse in the newer release precedes both breathing and water
// contact. A fatal pulse can insert drops, so reacquire the body.
void advance_fire(RuleContext& ctx, const Entity& body) {
    const auto fire = fire_time(body);
    const auto id = body.id;
    if (immune_to_fire(body.kind)) {
        if (fire) fire_time(*ctx.entity(id)) = 0;
        return;
    }
    const bool early = ctx.bundle().rules->lava == contracts::LavaContact::tick_start;
    const bool lava = early && body.tick_count && detail::in_lava(ctx, detail::entity_box(body));
    if (fire) {
        const bool wet = early && detail::water_at(ctx, detail::entity_box(body)).inside;
        auto& live = *ctx.entity(id);
        fire_time(live) = wet ? 0 : fire - 1;
        if (early && !wet && live.frozen_ticks > 0) {
            live.frozen_ticks = 0;
            live.contact.frost_modifier = false;
        }
        if (!wet && !lava && fire % 20 == 0) burn_creature(ctx, id);
    }
    if (lava) {
        ignite(ctx, id, 300, false);
        lava_hurt(ctx, id);
    }
}

struct Contact {
    CreatureDrag drag{};
    bool snow{}, cactus{}, berries{}, lava{}, water{}, rose{};
    int fire{}, campfire{};
};

void collect(RuleContext& ctx, const physics::Aabb& box, BlockPos feet, double low, Contact& out, bool ignores_web, bool ignores_berries, bool crust) {
    touching(ctx, box, [&](BlockPos pos, BlockState s) {
        if (ctx.bundle().protocol == 772 && fluid(s).is(BlockType::water)) {
            const auto above = ctx.world().contains_y(pos.y + 1) ? ctx.block(pos.relative(contracts::Direction::up))
                                                                  : blocks::air();
            out.water |= low < static_cast<float>(pos.y) + fluid_height(fluid(s), fluid(above));
        }
        if (!s.is(BlockType::other)) return false;
        const auto block = registry::block_of(s.registry_state());
        if (!block) return false;
        const auto name = registry::game_name(*block);
        if (name == "powder_snow") {
            // After a fall of more than 2.5 blocks it lands on the snow's
            // crust, and touches the snow only below that on 1.21.8; on
            // 1.21.4 also what ended a tick in the snow's cell (snow_catches).
            if (crust && low >= pos.y + static_cast<double>(.9f)) return false;
            out.snow = true;
            // Side overlap freezes the body, but only feet in the
            // snow acquire its restriction and reset fall distance.
            if (feet == pos) out.drag = CreatureDrag::powder_snow;
        } else if (name == "cobweb" && !ignores_web) out.drag = CreatureDrag::cobweb;
        else if (name == "cactus") out.cactus = true;
        else if (name == "wither_rose") out.rose = true;
        else if (name == "fire" || name == "soul_fire") out.fire = std::max(out.fire, name == "fire" ? 1 : 2);
        else if (name == "campfire" || name == "soul_campfire") {
            for (const auto& [key, value] : registry::properties(s.registry_state()))
                if (key == "lit" && value == "true") out.campfire = std::max(out.campfire, name == "campfire" ? 1 : 2);
        } else if (name == "sweet_berry_bush" && !ignores_berries) {
            out.drag = CreatureDrag::sweet_berry_bush;
            for (const auto& [key, value] : registry::properties(s.registry_state()))
                if (key == "age" && value != "0") out.berries = true;
        } else if (name == "lava" && ctx.bundle().rules->lava == contracts::LavaContact::after_move) {
            const auto above = ctx.world().contains_y(pos.y + 1) ? ctx.block(pos.relative(contracts::Direction::up))
                                                                  : blocks::air();
            out.lava |= low < static_cast<float>(pos.y) + lava_height(s, above);
        }
        return false;
    }, contact_inset);
}

void freeze(RuleContext& ctx, EntityId id, const Contact& touch) {
    const auto& body = *ctx.peek_entity(id);
    if (body.kind == EntityKind::skeleton || body.kind == EntityKind::stray) {
        // The normal skeleton held seven health throughout 442 turns
        // in powder. An equipped stray replaced it on turn 443.
        if (body.kind == EntityKind::stray || body.skeleton().no_ai || dead(body)) return;
        const auto& prior = body.skeleton();
        if (!touch.snow && prior.in_snow_time < 0 && prior.conversion_time < 0) return;
        auto& arm = ctx.entity(id)->skeleton();
        if (arm.in_snow_time >= 140) {
            if (arm.conversion_time < 0) arm.conversion_time = 300;
            else if (arm.conversion_time > 0) --arm.conversion_time;
        } else {
            arm.conversion_time = -1;
            if (touch.snow) ++arm.in_snow_time;
        }
        // Leaving after turn 145 still produces 296 on turn 146.
        // The missing prior contact resets the countdown on turn 147.
        if (!touch.snow) arm.in_snow_time = -1;
        return;
    }
    if (dead(body) || (!body.frozen_ticks && !touch.snow)) return;
    const bool melt = ctx.bundle().protocol == 772 && (touch.fire || touch.lava);
    const bool immune = body.kind == EntityKind::wither || body.kind == EntityKind::snow_golem ||
                        body.kind == EntityKind::polar_bear;
    const auto next = melt ? 0 : damage::frost(body.frozen_ticks, touch.snow && !immune);
    const bool hurts = !immune && next >= damage::frozen_max && body.tick_count % 40 == 0;
    // The attribute depends on the support at the end of this turn.
    // At 0.200000001 above a floor it still applies, at 0.200000003
    // it does not. Water and powder snow can also provide this cell.
    const auto feet = body.position;
    const auto under = contracts::block_of({feet.x, feet.y - .2f, feet.z});
    bool applied{};
    if (next > 0 && ctx.world().contains_y(under.y) && contracts::within_border(under)) {
        const auto state = ctx.block(under);
        applied = !state.is_air() && !state.is_unloaded();
    }
    if (next != body.frozen_ticks || body.contact.frost_modifier != applied) {
        auto& live = *ctx.entity(id);
        live.frozen_ticks = next;
        live.contact.frost_modifier = applied;
    }
    if (hurts) hit_environment(ctx, id, Environment::freeze);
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
    const bool blocked = e.kind != EntityKind::vex && in_wall(ctx, e, eye);
    if (e.undead_effects() || e.kind == EntityKind::armor_stand ||
        e.kind == EntityKind::guardian || e.kind == EntityKind::elder_guardian) {
        // Undead creatures do not consume air. Exposure is sampled
        // from the opening eye position only after their first turn.
        auto& undead = *ctx.entity(id);
        undead.air = damage::breathe(undead.air, false).air;
        if ((undead.kind == EntityKind::zombie || undead.kind == EntityKind::husk) && !undead.zombie().no_ai) {
            auto& z = undead.zombie();
            if (z.conversion_time > 0) --z.conversion_time;
            else if (z.conversion_time < 0) {
                if (!e.tick_count || !breathless(ctx, e, eye)) z.in_water_time = -1;
                else {
                    if (z.in_water_time < 600) ++z.in_water_time;
                    if (z.in_water_time >= 600) z.conversion_time = 300;
                }
            }
        }
        if (blocked) hit_environment(ctx, id, Environment::in_wall);
        return;
    }
    if (e.kind == EntityKind::iron_golem && breathless(ctx, e, eye)) {
        // A submerged golem keeps even a supplied negative Air value.
        if (blocked) hit_environment(ctx, id, Environment::in_wall);
        return;
    }
    // Squid and tadpoles lose air on land even when their goals are
    // disabled. A NoAI axolotl instead recovers four units each turn.
    const auto kind = e.kind;
    const bool gills = kind == EntityKind::squid || kind == EntityKind::glow_squid || kind == EntityKind::tadpole;
    const bool salamander = kind == EntityKind::axolotl;
    const bool dolphin = kind == EntityKind::dolphin;
    if (gills || salamander || dolphin || kind == EntityKind::turtle || kind == EntityKind::frog) {
        const auto original = e.air;
        const bool no_ai = e.mob().no_ai;
        auto breath = damage::breathe(original, false);
        bool dry{};
        if (dolphin) {
            breath = (!no_ai && breathless(ctx, e, eye)) ? damage::breathe(original, true) : damage::Breath{4800, false};
            if (!no_ai) {
                const bool wet = detail::water_at(ctx, detail::entity_box(e)).inside ||
                                 detail::climate::rain_at(ctx, contracts::block_of(at));
                auto& profile = ctx.entity(id)->mob().edit_equipped().profile;
                auto& remaining = contracts::wildlife::as<contracts::wildlife::Dolphin>(profile).moisture;
                remaining = wet ? 2400 : std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(remaining) - 1U);
                dry = remaining <= 0;
            }
        } else if (gills || (salamander && !no_ai)) {
            const bool wet = detail::water_at(ctx, detail::entity_box(e)).inside ||
                             (salamander && detail::climate::rain_at(ctx, contracts::block_of(at)));
            breath = wet ? damage::Breath{salamander ? 6000 : 300, false} : damage::breathe(original, true);
        } else if (salamander && original < 6000) {
            breath.air = std::min(original + 4, 6000);
        }
        if (breath.air != original) ctx.entity(id)->air = breath.air;
        if (blocked) hit_environment(ctx, id, Environment::in_wall);
        if (breath.drowns) {
            if (dolphin) ctx.record(TraceKind::creature_drown, contracts::block_of(at), id.value);
            if (salamander) detail::expose_hostile_mob(ctx, id, TraceKind::animal_environment_hurt, 2.f,
                contracts::animal_arrow_event::environment_flags(Environment::dry_out));
            else hit_environment(ctx, id, Environment::drown);
        }
        if (dry) hit_environment(ctx, id, Environment::dry_out);
        return;
    }
    const auto breath = damage::breathe(e.air, breathless(ctx, e, eye));
    if (breath.air != e.air) ctx.entity(id)->air = breath.air;
    // Suffocation precedes a simultaneous drowning pulse. The latter
    // still reaches observers even when the wall hit was lethal.
    if (blocked) hit_environment(ctx, id, Environment::in_wall);
    if (!breath.drowns) return;
    ctx.record(TraceKind::creature_drown, contracts::block_of(at), id.value);
    hit_environment(ctx, id, Environment::drown);
}

void check_floor(RuleContext& ctx, const Entity& body, Vec3 opening) {
    if (dead(body)) return;
    const auto id = body.id;
    const auto box = detail::entity_box(body);
    const auto feet = body.position;
    const bool late = ctx.bundle().protocol == 772;
    Contact touch;
    creature_sweep(box, {feet.x - opening.x, feet.y - opening.y, feet.z - opening.z}, late,
        [&](const physics::Aabb& at, double low) {
            collect(ctx, at, contracts::block_of(feet), low, touch, body.spider_family(),
                    body.kind == EntityKind::fox || body.kind == EntityKind::bee,
                    late && ctx.bundle().rules->id == contracts::portal_rules && body.fall_distance > 2.5);
        });
    const bool moved = std::abs(body.position.x - opening.x) > .003 || std::abs(body.position.z - opening.z) > .003;
    const bool immune = immune_to_fire(body.kind);
    const bool hot = !immune && hot_floor(ctx, body, box, opening);
    const bool fixed = held_immobile(body);
    const bool fish = body.fish_family();
    const auto next = fixed || fish ? CreatureDrag::none : touch.drag;
    if (next != body.contact.drag || (touch.drag != CreatureDrag::none && body.fall_distance)) {
        auto& live = *ctx.entity(id);
        live.contact.drag = next;
        if (touch.drag != CreatureDrag::none) {
            live.fall_distance = 0;
            if (fixed && animal_species(live.kind) && live.animal_traits().held_motion &&
                live.animal().no_gravity && live.velocity == Vec3{}) {
                auto traits = live.animal_traits();
                traits.held_motion = false;
                if (!live.set_animal_traits(traits)) throw std::logic_error("invalid stationary creature contact");
            }
        }
    }
    if (!immune) {
        if (touch.fire || touch.lava) ignite(ctx, id, touch.lava ? 300 : 160, true);
        if (touch.lava) lava_hurt(ctx, id);
        if (touch.fire) hit_environment(ctx, id, Environment::in_fire, touch.fire == 2);
        if (touch.campfire) hit_environment(ctx, id, Environment::campfire, touch.campfire == 2);
    }
    if (touch.cactus) hit_environment(ctx, id, Environment::cactus);
    if (hot) hit_environment(ctx, id, Environment::hot_floor);
    if (body.on_ground && !fish) detail::tread::stand(ctx, body);
    if (touch.berries && moved) hit_environment(ctx, id, Environment::sweet_berry_bush);
    if (touch.rose && ctx.bundle().rules->id == contracts::portal_rules) detail::roses::touch(ctx, id);
    const auto& after = *ctx.peek_entity(id);
    // A fish that reaches water is put out as its next turn starts.
    if (!fish && !dead(after) && fire_time(after) &&
        (touch.snow || touch.water || (!late && feet != opening && detail::water_at(ctx, box).inside) ||
         detail::climate::rain_at(ctx, contracts::block_of(feet)))) {
        if (late) {
            using enum contracts::cauldron_event::Action;
            fire_flag(ctx, after, animal_species(after.kind) ? neutral_immersed : hostile_immersed);
        }
        fire_time(*ctx.entity(id)) = 0;
    }
    freeze(ctx, id, touch);
}

} // namespace circuit::gameplay::animal

namespace circuit::gameplay::detail {

namespace {

void convert_pig(RuleContext& ctx, const Entity& old) {
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1))
        throw std::overflow_error("cannot reserve a converted piglin identity");

    const auto old_id = old.id;
    const auto cell = contracts::block_of(old.position);
    const auto& animal = old.animal();
    const auto traits = old.animal_traits();
    const bool burning = animal.timers.arrow_fire != 0;
    Entity body{EntityKind::zombified_piglin};
    body.position = old.position;
    body.velocity = old.velocity;
    body.on_ground = old.on_ground;
    body.fall_distance = old.fall_distance;
    body.last_tick = ctx.now();
    auto& z = body.zombie();
    z.baby = animal.timers.age < 0;
    z.no_ai = animal.timers.no_ai;
    z.no_gravity = animal.no_gravity;
    z.persistent = true;
    z.yaw = z.head_yaw = traits.body_yaw(animal.activity.yaw);
    z.pitch = traits.pitch;

    // A conversion equips a fresh sword and resets health, air and
    // ignition. A named pig retains the component in its own release.
    UndeadProfile gear;
    if (ctx.bundle().protocol == 769) gear.drop_chances.fill(.085f);
    gear.equipment[0] = {items::golden_sword, 1};
    gear.drop_chances[0] = .085f;
    if (!z.loadout.set(std::move(gear))) throw std::logic_error("invalid piglin equipment");
    const bool visible = old.animal_name_visible() && (ctx.bundle().protocol == 772 || !old.animal_name().empty());
    if (!body.set_animal_name(old.animal_name(), visible)) throw std::logic_error("invalid piglin name");
    auto list = old.animal_effects();
    static const auto poison = effects::id("poison").value(), regeneration = effects::id("regeneration").value();
    std::erase_if(list, [](const effects::Effect& e) { return e.id == poison || e.id == regeneration; });
    if (!body.set_splash_effects(std::move(list))) throw std::logic_error("invalid piglin effects");
    if (!body.set_tags(old.tags())) throw std::logic_error("invalid piglin tags");
    LevelRandom child(own_random(old).next_long());
    keep_random(body, child);

    leads::carry(old, body);
    leads::let_go(ctx, old);
    // Reserve and prepare before removing the pig. Spawning may
    // invalidate every reference into the old entity table.
    if (animal.pig.read().rider != contracts::PlayerKey{}) mounts::release(ctx, *ctx.entity(old_id));
    const auto fresh = ctx.spawn_entity(body);
    record_spawn(ctx, fresh, body);
    ctx.record(TraceKind::entity_removed, cell, old_id.value, static_cast<std::uint64_t>(RemovalReason::despawned), 0);
    ctx.remove_entity(old_id);
    ctx.record(TraceKind::piglin_conversion, cell, old_id.value, fresh.value, burning);
}

} // namespace

void strike_creature(RuleContext& ctx, EntityId target, EntityId lightning) {
    const auto* before = ctx.peek_entity(target);
    if (!before) return;
    if (before->fish_family()) {
        if (!before->fish().health) return;
        auto& body = *ctx.entity(target);
        auto& fire = body.fish().fire;
        if (fire <= 0 && body.last_tick == ctx.now()) {
            using contracts::cauldron_event::Action;
            ctx.record(TraceKind::cauldron_contact, contracts::block_of(body.position), target.value, lightning.value,
                       contracts::cauldron_event::payload(Action::creature_struck, body.position));
        }
        if (fire < 0) fire = 160;
        else if (fire < max_creature_fire) ++fire;
        using namespace contracts::animal_arrow_event;
        expose_fish(ctx, target, TraceKind::animal_environment_hurt, 5.f, environment_flags(Environment::lightning_bolt));
        return;
    }
    if (animal::dead(*before)) return;
    if (before->kind == EntityKind::creeper) ctx.entity(target)->creeper().powered = true;
    if (before->kind == EntityKind::pig && ctx.difficulty()) {
        convert_pig(ctx, *before);
        return;
    }
    if (before->kind == EntityKind::villager && ctx.difficulty()) {
        village::strike(ctx, *before);
        return;
    }
    // A later active bolt tick can damage the replacement. Its fire
    // immunity prevents an ignition timer from surviving that turn.
    if (animal::immune_to_fire(before->kind)) {
        animal::hit_environment(ctx, target, contracts::animal_arrow_event::Environment::lightning_bolt);
        return;
    }

    auto& body = *ctx.entity(target);
    auto& fire = animal::fire_time(body);
    if (!fire && body.last_tick == ctx.now()) {
        using contracts::cauldron_event::Action;
        ctx.record(TraceKind::cauldron_contact, contracts::block_of(body.position), target.value, lightning.value,
                   contracts::cauldron_event::payload(Action::creature_struck, body.position));
    }
    // 769 resets a dry creature to -1 after its first turn. The
    // increment from -1 starts eight seconds of fire. A fresh body
    // and a dry 772 creature both start from zero and gain one tick.
    if (!fire && ctx.bundle().protocol == 769 && body.tick_count) fire = 160;
    else if (fire < max_creature_fire) ++fire;
    animal::note_ignition(body);
    // Armor and Resistance affect the strike. Fire Resistance only
    // shields subsequent burning. Drops see the new fire clock.
    animal::hit_environment(ctx, target, contracts::animal_arrow_event::Environment::lightning_bolt);
}

} // namespace circuit::gameplay::detail

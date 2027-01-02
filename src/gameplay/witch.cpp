// SPDX-License-Identifier: AGPL-3.0-only
#include "witch.hpp"
#include "block_ray.hpp"
#include "raid.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include "entity_bearing.hpp"
#include "internal.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail {

std::string_view witch_potion(WitchDrink drink) noexcept {
    switch (drink) {
    case WitchDrink::healing: return "minecraft:healing";
    case WitchDrink::fire_resistance: return "minecraft:fire_resistance";
    case WitchDrink::water_breathing: return "minecraft:water_breathing";
    case WitchDrink::swiftness: return "minecraft:swiftness";
    case WitchDrink::none: return {};
    }
    return {};
}

namespace {

struct Target {
    contracts::Vec3 feet{};
    double eyes{};
    bool slowed{}, poisoned{}, weak{};
    float ally_health{};
};

template<class List>
bool under(const List& active, std::string_view name) {
    const auto id = effects::id(name);
    return id && std::ranges::find(active, *id, &effects::Effect::id) != active.end();
}

std::optional<Target> support(RuleContext& ctx, const Entity& actor) {
    const auto* attack = raids::joined(ctx, actor);
    if (!attack || !attack->active || attack->status != RaidStatus::ongoing) return {};
    const auto p = actor.position;
    std::optional<Target> ally;
    double nearest = 16.;
    for (const auto& member : attack->members) {
        const auto* e = ctx.find_leash_holder({member.uuid.hi, member.uuid.lo});
        if (!e || !raider(e->kind) || e->mob().health <= 0.f) continue;
        const auto q = e->position;
        const auto dist = std::hypot(p.x-q.x, p.y-q.y, p.z-q.z);
        if (dist >= nearest) continue;
        const auto h = entity_eye_height(*e);
        if (!h || first_block(ctx, {p.x,p.y+1.62f,p.z}, {q.x,q.y+*h,q.z}, RayPurpose::item)) continue;
        ally = Target{q,*h,false,false,false,e->mob().health};
        nearest = dist;
    }
    return ally;
}

std::optional<Target> current(RuleContext& ctx, const Entity& actor, std::optional<contracts::Vec3> golem) {
    if (const auto ally = support(ctx, actor)) return ally;
    if (golem) return Target{*golem, 2.295f};
    const auto player = actor.mob().activity.target;
    if (player == contracts::PlayerKey{}) return {};
    const auto* inv = ctx.peek_player(player);
    if (!inv || !inv->avatar) return {};
    const auto& a = *inv->avatar;
    const auto pose = ctx.player_pose(player);
    return Target{a.position, player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose),
                  under(a.living.effects, "slowness"), under(a.living.effects, "poison"),
                  under(a.living.effects, "weakness")};
}

void consume(Entity& actor, WitchDrink drink) {
    auto& m = actor.mob();
    if (drink == WitchDrink::healing) {
        m.health = std::min(actor.maximum_health(), m.health + 4.f);
        return;
    }
    LivingState state;
    state.effects = actor.animal_effects();
    for (const auto& level : potions::effects(potions::id(witch_potion(drink)).value()))
        living::give(state, effects::id(level.effect).value(), {level.amplifier, level.duration});
    if (!actor.set_splash_effects(std::move(state.effects)))
        throw std::logic_error("invalid witch potion effects");
}

WitchDrink choose(const Entity& actor, double distance, LevelRandom& random) {
    const auto& mob = actor.mob();
    const auto& active = actor.animal_effects();
    // Opening air depletion excludes a bubble column and an eye above
    // the waterline. The trial weights approximate the observed delays.
    if (actor.air < 300 && !under(active, "water_breathing") && random.next_float() < .15f)
        return WitchDrink::water_breathing;
    if (mob.activity.arrow_fire && !under(active, "fire_resistance") && random.next_float() < .15f)
        return WitchDrink::fire_resistance;
    if (mob.health < 26.f && random.next_float() < .05f) return WitchDrink::healing;
    if (distance > 11. && !under(active, "speed") && random.next_float() < .5f) return WitchDrink::swiftness;
    return WitchDrink::none;
}

void launch(RuleContext& ctx, Entity& actor, Target target, LevelRandom& random) {
    const auto* game = ctx.data();
    if (!game || !game->with_potion || !game->splash_effects_of) return;
    const auto p = actor.position;
    const contracts::Vec3 muzzle{p.x, p.y + 1.62f - .1f, p.z};
    const double x = target.feet.x - p.x, z = target.feet.z - p.z, distance = std::hypot(x, z);
    const auto name = target.ally_health > 0.f ? remedy(target.ally_health) :
                      distance >= 8. && !target.slowed ? "minecraft:slowness" :
                      !target.poisoned ? "minecraft:poison" :
                      distance <= 3. && !target.weak && random.next_float() < .25f ? "minecraft:weakness" :
                      "minecraft:harming";
    auto patch = game->with_potion({}, name);
    if (!patch) return;
    contracts::ItemStack bottle{items::splash_potion, 1, 0, std::move(*patch)};
    if (!game->splash_effects_of(bottle)) return;

    // The observed first velocity arcs above the direct line at long
    // range. Keep dispersion on the projectile's private stream.
    const double y = target.feet.y + target.eyes - 1.1 - p.y + .2 * distance;
    const double length = std::hypot(x, y, z);
    if (length < 1.e-4) return;
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1))
        throw std::overflow_error("cannot reserve a witch potion identity");
    LevelRandom flight(random.next_long());
    const auto component = [&](double v) {
        const auto first = flight.next_double();
        return (v / length + (first - flight.next_double()) * .0172275 * 8.) * .75;
    };
    Entity potion{EntityKind::splash};
    potion.position = muzzle;
    potion.velocity = {component(x), component(y), component(z)};
    auto& body = potion.splash();
    body.set_mob_owner(actor.uuid);
    auto& shot = body.thrown.emplace();
    const auto v = potion.velocity;
    shot.yaw = arrow_angle(v.z, v.x);
    shot.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
    shot.projectile = std::move(bottle);
    const auto thrower = actor.id;
    const bool silent = actor.mob().silent;
    const auto pitch = .8f + random.next_float() * .4f;
    keep_random(potion, flight);
    keep_random(actor, random);
    const auto id = ctx.spawn_entity(potion);
    record_spawn(ctx, id, potion);
    if (!silent) projectile_sound(ctx, TraceKind::witch_throw, thrower, p, pitch);
}

} // namespace

void witch_turn(RuleContext& ctx, Entity& actor, std::optional<contracts::Vec3> golem) {
    auto& m = actor.mob();
    auto& w = m.edit_witch();
    const auto target = current(ctx, actor, golem);
    const bool visible = target && (target->ally_health > 0.f || !m.activity.unseen);
    w.seen = visible ? std::min<int>(5, w.seen + 1) : 0;
    if (!target) w.next_throw = 0;
    const double distance = target ? std::hypot(target->feet.x - actor.position.x, target->feet.y - actor.position.y,
                                                 target->feet.z - actor.position.z) : 0.;
    const bool ready = target && w.next_throw == 1;
    if (target) {
        if (!w.next_throw) w.next_throw = 60;
        else if (w.next_throw > 1) --w.next_throw;
    }
    auto random = own_random(actor);
    if (w.drinking()) {
        // Both releases include the last holding frame at zero.
        if (w.remaining) --w.remaining;
        else {
            const auto completed = w.drink;
            w.drink = WitchDrink::none;
            consume(actor, completed);
        }
        return;
    }
    w.drink = choose(actor, distance, random);
    if (w.drinking()) {
        w.remaining = 32;
        const auto pitch = .8f + random.next_float() * .4f;
        if (!m.silent) projectile_sound(ctx, TraceKind::witch_drink, actor.id, actor.position, pitch);
    } else if (ready && visible) {
        w.next_throw = 60;
        keep_random(actor, random);
        launch(ctx, actor, *target, random);
        return;
    }
    keep_random(actor, random);
}

} // namespace circuit::gameplay::detail

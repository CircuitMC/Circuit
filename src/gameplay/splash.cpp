// SPDX-License-Identifier: AGPL-3.0-only
#include "body_candidates.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include "splash.hpp"
#include <circuit/contracts/splash_extinguish.hpp>
#include "splash_contact.hpp"
#include "cow_breeding.hpp"
#include "enderman.hpp"
#include "internal.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <limits>
#include <numbers>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;
using contracts::EntityId;
using contracts::PlayerKey;
using Box = physics::Aabb;

constexpr double width = .25;

double gap(double low, double high, double a, double b) noexcept {
    return std::max({low - b, a - high, 0.});
}

// Knockback starts at the point of impact. Directly centered victims
// still get a full push. Use their identity and the saved flight stream
// so changing the number of neighbors does not rotate that push.
Vec3 direction(const Entity& potion, const Entity& target) {
    const double dx = target.position.x - potion.position.x;
    const double dz = target.position.z - potion.position.z;
    if (dx * dx + dz * dz >= 1e-8) return {dx, 0, dz};
    auto rng = own_random(potion);
    LevelRandom draw(std::bit_cast<std::int64_t>(static_cast<std::uint64_t>(rng.next_int()) ^ target.id.value));
    const auto angle = draw.next_double() * (2 * std::numbers::pi);
    return {std::cos(angle), 0, std::sin(angle)};
}

bool apply_to_body(RuleContext& ctx, const Entity& potion, EntityId id, double strength,
                   const GameData::SplashEffects& contents) {
    const bool cloud = potion.kind == EntityKind::area_effect_cloud;
    bool accepted = false;
    for (auto [effect, level] : contents.effects) {
        const auto* before = ctx.peek_entity(id);
        if (!before || !animal::accepts_arrow(*before)) break;
        const bool undead = before->undead_effects();
        // Poison and regeneration do not spend a cloud application on
        // undead. A compatible dose hidden by a stronger one still does.
        if (undead && (effect == 9 || effect == 18)) continue;
        if (before->kind == EntityKind::wither_skeleton && effect == 19) continue;
        if (before->kind == EntityKind::wither && !effects::instant(effect)) continue;
        if (before->spider_family() && effect == 18) continue;
        accepted = true;
        const bool mite = before->kind == EntityKind::endermite;
        if (!effects::instant(effect)) {
            if (!level.duration) continue;
            if (!cloud) {
                level.duration = splash_duration(level.duration, strength);
                if (level.duration != effects::infinite && level.duration <= 20) continue;
            }
            LivingState list;
            list.effects = before->animal_effects();
            const auto found = std::ranges::find(list.effects, effect, &effects::Effect::id);
            const bool added = found == list.effects.end();
            const auto previous = added ? effects::Level{} : found->levels.front();
            living::give(list, effect, level);
            const auto next = std::ranges::find(list.effects, effect, &effects::Effect::id);
            if (next == list.effects.end()) continue;
            const auto top = next->levels.front();
            const bool completed = before->last_tick == ctx.now();
            const auto cell = contracts::block_of(before->position);
            if (!ctx.entity(id)->set_splash_effects(std::move(list.effects)))
                throw std::logic_error("invalid splash effects");
            if (added || top != previous) {
                const auto bits = contracts::splash_effect::pack(effect, top.amplifier, top.duration,
                                                               top.ambient, top.particles, top.icon, added);
                ctx.record(cloud ? TraceKind::animal_cloud_effect : TraceKind::animal_splash_effect,
                           cloud ? contracts::block_of(potion.position) : cell, id.value, completed, bits);
            }
            continue;
        }
        if (effect != 5 && effect != 6) continue;
        // Instant healing harms undead and instant damage heals them.
        const auto result = undead ? (effect == 5 ? 6 : 5) : effect;
        const auto amount = splash_amount(result, level.amplifier, strength);
        if (!(amount > 0)) continue;
        const auto* ground = ground_mob_profile(before->kind);
        const auto limit = before->undead_family() ? contracts::skeleton_max_health(skeleton_species(before->kind)) :
                           ground ? ground_body(*before).health :
                           mite ? 8.f : before->fish_family() ? 3.f : static_cast<float>(AnimalInjury::maximum(before->kind));
        if (result == 5) {
            if (before->undead_family()) {
                auto& health = ctx.entity(id)->undead().health;
                health = std::min(limit, health + amount);
            } else if (before->has_ground_body()) {
                auto& health = ctx.entity(id)->hostile_mob().health;
                health = std::min(limit, health + amount);
            } else if (before->fish_family()) {
                auto& health = ctx.entity(id)->fish().health;
                health = std::min(limit, health + amount);
            } else if (mite) {
                auto& health = ctx.entity(id)->endermite().health;
                health = std::min(limit, health + amount);
            } else {
                const auto health = std::min(limit, before->animal_health() + amount);
                const auto prior = before->animal_last_hit();
                if (!ctx.entity(id)->set_animal_health(health, prior))
                    throw std::logic_error("invalid splash healing");
            }
        } else {
            if (!cloud && before->kind == EntityKind::enderman) {
                (void)enderman::projectile(ctx, id);
                continue;
            }
            auto source = potion;
            source.velocity = direction(potion, *before);
            // Keep the raw hit through the immunity comparison and Resistance.
            const auto raw = std::min<double>(std::numeric_limits<int>::max(), amount);
            animal::hit_splash_animal(ctx, source, id, static_cast<int>(raw));
        }
    }
    return accepted;
}

void douse(RuleContext& ctx, const BlockIntersection& face, Vec3 velocity) {
    using enum contracts::Direction;
    const auto side = face.axis == 0 ? (velocity.x > 0 ? west : east) :
                      face.axis == 1 ? (velocity.y > 0 ? down : up) : (velocity.z > 0 ? north : south);
    const auto front = face.block.relative(side);
    extinguish_splash(ctx, front);
    extinguish_splash(ctx, face.block);
    for (const auto d : {north, south, west, east}) {
        const auto cell = front.relative(d);
        if (cell != face.block) extinguish_splash(ctx, cell);
    }
}
} // namespace

bool cloud_body_effects(RuleContext& ctx, const Entity& cloud, EntityId target,
                        const GameData::SplashEffects& dose) {
    return apply_to_body(ctx, cloud, target, .5, dose);
}

double splash_strength(unsigned protocol, Vec3 impact, Vec3 feet, Box target, bool direct) noexcept {
    const auto potion = physics::box_at(impact, width, width);
    if (!potion.inflate(4, 2, 4).intersects(target)) return 0;
    if (direct) return 1;
    double dx = feet.x - impact.x, dy = feet.y - impact.y, dz = feet.z - impact.z;
    if (protocol == 772) {
        dx = gap(potion.min_x, potion.max_x, target.min_x, target.max_x);
        dy = gap(potion.min_y, potion.max_y, target.min_y, target.max_y);
        dz = gap(potion.min_z, potion.max_z, target.min_z, target.max_z);
    }
    const auto squared = dx * dx + dy * dy + dz * dz;
    return squared < 16 ? 1. - std::sqrt(squared) / 4. : 0.;
}

void break_splash(RuleContext& ctx, const Entity& flight, Vec3 at, EntityId direct,
                  PlayerKey player, const BlockIntersection* face) {
    // A lethal hit may insert drops and invalidate live entity pointers.
    // Own the shot and collect the candidates before any publication.
    Entity potion = flight;
    potion.position = at;
    const auto& shot = *potion.splash().thrown;
    auto contents = potion_dose(ctx.data(), shot.projectile, potion.splash().lingering);
    if (!contents) return;
    const auto protocol = ctx.bundle().protocol;
    if (contents->water && face) douse(ctx, *face, potion.velocity);
    if (potion.splash().lingering && !contents->effects.empty()) {
        if (contents->cloud_item.empty()) return;
        if (!ctx.can_spawn_linked(1)) throw std::overflow_error("no identity for a lingering cloud");
        Entity cloud{EntityKind::area_effect_cloud};
        cloud.position = at;
        cloud.last_tick = ctx.now();
        cloud.seeded = true;
        cloud.own_random = potion.own_random;
        auto& area = cloud.area_cloud();
        area.radius = 3.f;
        auto& dose = area.potion.edit();
        dose.potion = std::move(contents->cloud_item);
        dose.owner = shot.owner;
        dose.color = contents->color | 0xff000000U;
        const auto id = ctx.spawn_entity(cloud);
        record_spawn(ctx, id, cloud);
    } else if (contents->water || !contents->effects.empty()) {
        const auto players = ctx.presences();
        const auto ids = body_candidates(ctx, contracts::block_of({at.x - 5, at.y - 4, at.z - 5}),
                                               contracts::block_of({at.x + 5, at.y + 3, at.z + 5}));
        for (const auto& p : players) {
            if (p.spectator) continue;
            const auto* inv = ctx.peek_player(p.player);
            if (!inv || !inv->avatar || inv->avatar->position != p.position) continue;
            const bool sleep = inv->avatar->sleeping_at.has_value();
            const auto pose = ctx.player_pose(p.player);
            const auto box = physics::box_at(p.position, sleep ? .2f : .6f,
                                             sleep ? .2f : pose == 3 ? .6f : pose == 5 ? 1.5f : 1.8f);
            const auto strength = splash_strength(contents->water ? 769 : protocol, at, p.position, box,
                                                   !contents->water && p.player == player);
            if (strength > 0) splash_player(ctx, p.player, potion, strength, *contents);
        }
        for (auto id : ids) {
            const auto* body = ctx.peek_entity(id);
            if (!body || !animal::accepts_arrow(*body)) continue;
            // Even on 1.21.8, water reaches feet at 3.999 but leaves a
            // burning cow or endermite at exactly four blocks untouched.
            const auto strength = splash_strength(contents->water ? 769 : protocol, at, body->position,
                                                   entity_box(*body), !contents->water && id == direct);
            if (!(strength > 0)) continue;
            if (contents->water) {
                using namespace contracts::splash_extinguish;
                if (body->kind == EntityKind::enderman || body->kind == EntityKind::blaze ||
                    body->kind == EntityKind::strider) {
                    const bool tall = body->kind == EntityKind::enderman;
                    auto source = potion;
                    source.velocity = direction(potion, *body);
                    (void)animal::hit_splash_animal(ctx, source, id, 1);
                    if (tall) (void)enderman::projectile(ctx, id);
                    body = ctx.peek_entity(id);
                    if (!body || !body->mob().health) continue;
                }
                const bool mite = body->kind == EntityKind::endermite;
                const bool undead = body->undead_family();
                const auto fire = undead ? body->undead().activity.arrow_fire :
                                  body->has_ground_body() ? body->hostile_mob().activity.arrow_fire :
                                  body->fish_family() ? body->fish().fire :
                                  mite ? body->endermite().activity.arrow_fire : body->animal().timers.arrow_fire;
                if (fire <= 0) continue;
                const auto feet = body->position;
                if (undead) ctx.entity(id)->undead().activity.arrow_fire = 0;
                else if (body->has_ground_body()) ctx.entity(id)->hostile_mob().activity.arrow_fire = 0;
                else if (body->fish_family()) ctx.entity(id)->fish().fire = protocol == 769 ? -1 : 0;
                else if (mite) ctx.entity(id)->endermite().activity.arrow_fire = 0;
                else ctx.entity(id)->animal().timers.arrow_fire = 0;
                ctx.record(TraceKind::splash_extinguished, contracts::block_of(feet), id.value, 0,
                           payload(mite || undead || body->spider_family() || body->kind == EntityKind::silverfish ||
                               body->fire_mob() || body->kind == EntityKind::enderman ?
                               Subject::hostile : Subject::neutral, feet));
            }
            apply_to_body(ctx, potion, id, strength, *contents);
        }
    }
    ctx.record(TraceKind::splash_hit, contracts::block_of(at), potion.id.value,
               contents->instant ? 2007 : 2002, contents->color);
}
} // namespace circuit::gameplay::detail

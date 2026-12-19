// SPDX-License-Identifier: AGPL-3.0-only
#include "splash.hpp"
#include <circuit/contracts/splash_extinguish.hpp>
#include "splash_contact.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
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

void apply_to_body(RuleContext& ctx, const Entity& potion, EntityId id, double strength,
                   const GameData::SplashEffects& contents) {
    for (auto [effect, level] : contents.effects) {
        const auto* before = ctx.peek_entity(id);
        if (!before || !animal::accepts_arrow(*before)) break;
        const bool mite = before->kind == EntityKind::endermite;
        if (!effects::instant(effect)) {
            level.duration = splash_duration(level.duration, strength);
            if (level.duration != effects::infinite && level.duration <= 20) continue;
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
                ctx.record(TraceKind::animal_splash_effect, cell, id.value, completed, bits);
            }
            continue;
        }
        if (effect != 5 && effect != 6) continue;
        const auto amount = splash_amount(effect, level.amplifier, strength);
        if (!(amount > 0)) continue;
        const auto limit = mite ? 8.f : static_cast<float>(AnimalInjury::maximum(before->kind));
        if (effect == 5) {
            if (mite) {
                auto& health = ctx.entity(id)->endermite().health;
                health = std::min(limit, health + amount);
            } else {
                const auto health = std::min(limit, before->animal_health() + amount);
                const auto prior = before->animal_last_hit();
                if (!ctx.entity(id)->set_animal_health(health, prior))
                    throw std::logic_error("invalid splash healing");
            }
        } else {
            auto source = potion;
            source.velocity = direction(potion, *before);
            // Keep the raw hit through the immunity comparison and Resistance.
            const auto raw = std::min<double>(std::numeric_limits<int>::max(), amount);
            animal::hit_splash_animal(ctx, source, id, static_cast<int>(raw));
        }
    }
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
    const auto* data = ctx.data();
    if (!data || !data->splash_effects_of) return;
    const auto contents = data->splash_effects_of(potion.splash().thrown->projectile);
    if (!contents) return;
    const auto protocol = ctx.bundle().protocol;
    if (contents->water && face) douse(ctx, *face, potion.velocity);
    if (contents->water || !contents->effects.empty()) {
        const auto players = ctx.presences();
        const auto ids = ctx.entities_in_cells(contracts::block_of({at.x - 5, at.y - 4, at.z - 5}),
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
                const bool mite = body->kind == EntityKind::endermite;
                const auto fire = mite ? body->endermite().activity.arrow_fire : body->animal().timers.arrow_fire;
                if (!fire) continue;
                const auto feet = body->position;
                if (mite) ctx.entity(id)->endermite().activity.arrow_fire = 0;
                else ctx.entity(id)->animal().timers.arrow_fire = 0;
                ctx.record(TraceKind::splash_extinguished, contracts::block_of(feet), id.value, 0,
                           payload(mite ? Subject::hostile : Subject::neutral, feet));
            }
            apply_to_body(ctx, potion, id, strength, *contents);
        }
    }
    ctx.record(TraceKind::splash_hit, contracts::block_of(at), potion.id.value,
               contents->instant ? 2007 : 2002, contents->color);
}
} // namespace circuit::gameplay::detail

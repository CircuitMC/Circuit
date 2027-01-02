// SPDX-License-Identifier: AGPL-3.0-only
#include "firework.hpp"
#include "internal.hpp"
#include "leash.hpp"
#include "entity_bearing.hpp"
#include "block_ray.hpp"
#include "cow_breeding.hpp"
#include "creature_firework.hpp"
#include <circuit/gameplay/player.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/items.hpp>
#include <bit>
#include <cmath>
#include <algorithm>
#include <circuit/gameplay/sky.hpp>
#include <numbers>

namespace circuit::gameplay::detail {
using contracts::ErrorCode;

std::optional<GameData::Fireworks> rocket_payload(const RuleContext& ctx, const ItemStack& item) {
    if (item.item != items::firework_rocket || item.empty() || item.damage ||
        item.count > contracts::max_stack_size) return {};
    if (item.components.empty()) return GameData::Fireworks{};
    const auto* data = ctx.data();
    if (!data || !data->fireworks_of || item.components.protocol() != ctx.bundle().protocol) return {};
    const auto value = data->fireworks_of(item.components);
    if (!value || value->explosions > 256) return {};
    return value;
}

Entity make_rocket(contracts::PlayerKey owner, Vec3 at, Vec3 velocity, bool angled, const ItemStack& stack,
                   GameData::Fireworks stars, LevelRandom& random) {
    Entity entity(EntityKind::firework_rocket);
    entity.position = at;
    entity.velocity = velocity;
    auto& r = entity.rocket();
    r.projectile = stack;
    r.owner = owner;
    r.angled = angled;
    r.left_owner = owner == contracts::PlayerKey{};
    if (angled) {
        r.yaw = arrow_angle(velocity.z, velocity.x);
        r.pitch = arrow_angle(std::hypot(velocity.x, velocity.z), velocity.y);
    }
    // Minecraft Wiki, Firework Rocket, entity data. Draw the fuse once.
    // A restored rocket retains even the original roll of its last tick.
    r.explosions = stars.explosions;
    r.lifetime = 10 * (1 + stars.flight) + random.next_int(6);
    r.lifetime += random.next_int(7);
    keep_random(entity, random);
    return entity;
}

namespace {
bool can_launch(RuleContext& ctx, Vec3 at) {
    return contracts::within_border(at) && entity_level(ctx, at.y) &&
           ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at))) && ctx.final_ids() && ctx.can_spawn_linked(1);
}

LevelRandom launch_stream(RuleContext& ctx) {
    if (ctx.bundle().rules->id == contracts::portal_rules) return beside_level(ctx);
    return LevelRandom(ctx.random_draws([](LevelRandom& r) { return r.next_long(); }));
}

double jitter(LevelRandom& random, double spread) {
    const double first = random.next_double();
    return (first - random.next_double()) * spread;
}
} // namespace

contracts::Result<std::function<void()>> plan_rocket(RuleContext& ctx, const contracts::PlayerUse& c) {
    if (!(c.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    const auto* inv = ctx.peek_player(c.player);
    const auto here = ctx.presence_of(c.player);
    if (!inv || !inv->avatar || !here || here->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    if (a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at || a.dimension != ctx.dimension() ||
        a.position != here->position || a.held > 8 || a.held != here->held ||
        (c.slot != contracts::offhand_slot && c.slot != contracts::hotbar_first + a.held) ||
        (a.game_mode != 1 && !survival_like(a.game_mode))) return std::unexpected(ErrorCode::not_usable);
    const auto offset = contracts::offset(c.face);
    const Vec3 at{c.pos.x + static_cast<double>(c.cursor_x) + .15 * offset.dx,
                  c.pos.y + static_cast<double>(c.cursor_y) + .15 * offset.dy,
                  c.pos.z + static_cast<double>(c.cursor_z) + .15 * offset.dz};
    if (!can_launch(ctx, at)) return std::unexpected(ErrorCode::not_usable);
    const auto stack = inv->slots[c.slot];
    const auto stars = rocket_payload(ctx, stack);
    if (!stars) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, c, at, stack, stars = *stars, consume = a.game_mode != 1] {
        auto random = c.wear_stream ? LevelRandom(std::bit_cast<std::int64_t>(*c.wear_stream)) : launch_stream(ctx);
        const Vec3 start{jitter(random, .002297), .05, jitter(random, .002297)};
        // Both releases send the whole held stack before shrinking the hand.
        const auto entity = make_rocket(c.player, at, start, false, stack, stars, random);
        record_spawn(ctx, ctx.spawn_entity(entity), entity);
        if (consume) {
            auto& player = ctx.player(c.player);
            auto& hand = player.slots[c.slot];
            if (!--hand.count) hand = {};
            record_slot(ctx, player, c.slot);
        }
    };
}

contracts::Result<std::function<void()>> plan_boost(RuleContext& ctx, const contracts::PlayerBoost& c) {
    const auto* inv = ctx.peek_player(c.player);
    const auto owner = ctx.presence_of(c.player);
    if (!inv || !inv->avatar || !owner || owner->spectator || ctx.bundle().rules->id != contracts::portal_rules)
        return std::unexpected(ErrorCode::not_usable);
    const auto& a = *inv->avatar;
    if (!a.glide || a.living.dead || a.living.health <= 0 || a.awaiting_credits || a.sleeping_at || a.on_ground ||
        a.dimension != ctx.dimension() || a.position != owner->position || a.held > 8 || a.held != owner->held ||
        (c.slot != contracts::offhand_slot && c.slot != contracts::hotbar_first + a.held) ||
        (a.game_mode != 1 && !survival_like(a.game_mode)) || !can_launch(ctx, a.position))
        return std::unexpected(ErrorCode::not_usable);
    const auto stack = inv->slots[c.slot];
    const auto stars = rocket_payload(ctx, stack);
    if (!stars) return std::unexpected(ErrorCode::not_usable);
    auto release = leads::release_for_boost(ctx, c.player, a.position);
    if (!release) return std::unexpected(release.error());
    return [&ctx, c, at = a.position, stack, stars = *stars, consume = a.game_mode != 1, release = std::move(*release)] {
        LevelRandom random(std::bit_cast<std::int64_t>(c.stream));
        const Vec3 start{jitter(random, .002297), .05, jitter(random, .002297)};
        auto entity = make_rocket(c.player, at, start, false, stack, stars, random);
        entity.rocket().attached = true;
        record_spawn(ctx, ctx.spawn_entity(entity), entity);
        if (consume) {
            auto& player = ctx.player(c.player);
            auto& hand = player.slots[c.slot];
            if (!--hand.count) hand = {};
            record_slot(ctx, player, c.slot);
        }
        release();
    };
}

Vec3 carry_rocket(RuleContext& ctx, Entity& e) {
    const auto key = e.rocket().owner;
    const auto* inv = ctx.peek_player(key);
    if (!inv || !inv->avatar) return e.position;
    const auto& p = *inv->avatar;
    auto at = p.position;
    if (p.glide) {
        constexpr auto radians = std::numbers::pi_v<float> / 180.f;
        const float yaw = p.yaw * radians, pitch = p.pitch * radians;
        const float cosine = table_cos(pitch);
        const Vec3 look{-table_sin(yaw) * cosine, -table_sin(pitch), table_cos(yaw) * cosine};
        const auto accelerate = [](double current, double aim) {
            return current + aim * .1 + (aim * 1.5 - current) * .5;
        };
        const auto v = p.glide->motion;
        e.velocity = {accelerate(v.x, look.x), accelerate(v.y, look.y), accelerate(v.z, look.z)};
        const bool left = inv->slots[contracts::hotbar_first + p.held].item != items::firework_rocket &&
                          inv->slots[contracts::offhand_slot].item == items::firework_rocket;
        const float angle = ((left ? 80.f : -80.f) - p.yaw) * radians;
        at.x += .5f * table_sin(angle);
        at.z += .5f * table_cos(angle);
        auto& flight = *ctx.player(key).avatar;
        flight.glide->motion = e.velocity;
        flight.vertical_motion = std::clamp(e.velocity.y, -4., 0.);
    } else {
        e.velocity = {0, p.vertical_motion, 0};
    }
    return contracts::within_border(at) && entity_level(ctx, at.y) &&
           ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at))) ? at : e.position;
}

bool dispense_rocket(RuleContext& ctx, BlockPos pos, Direction facing, const ItemStack& stack) {
    const auto axis = contracts::offset(facing);
    // A single-precision offset from the exact center of the face.
    constexpr double edge = .5 + .00001f;
    const Vec3 at{pos.x + .5 + edge * axis.dx, pos.y + .5 + edge * axis.dy, pos.z + .5 + edge * axis.dz};
    if (!can_launch(ctx, at)) return false;
    const auto stars = rocket_payload(ctx, stack);
    if (!stars) return false;
    auto random = launch_stream(ctx);
    const auto component = [&](int face) { return .5 * (face + jitter(random, .0172275)); };
    const Vec3 start{component(axis.dx), component(axis.dy), component(axis.dz)};
    auto single = stack;
    single.count = 1;
    const auto entity = make_rocket({}, at, start, true, single, *stars, random);
    record_spawn(ctx, ctx.spawn_entity(entity), entity);
    ctx.record(TraceKind::level_event, pos, 1004);
    ctx.record(TraceKind::level_event, pos, 2000, std::to_underlying(facing));
    return true;
}

void explode_firework(RuleContext& ctx, const Entity& rocket) {
    const auto origin = rocket.position;
    const auto& payload = rocket.rocket();
    const auto force = 5 + 2 * payload.explosions;
    if (payload.attached && ctx.presence_of(payload.owner))
        hit_player_firework(ctx, payload.owner, rocket, static_cast<float>(force));
    const auto damage_at = [&](Vec3 feet, double height) -> std::optional<float> {
        const double dx = feet.x - origin.x, dy = feet.y - origin.y, dz = feet.z - origin.z;
        const double d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > 25.) return {};
        const Vec3 body{feet.x, feet.y + height * .5, feet.z};
        if (first_block(ctx, origin, feet, RayPurpose::projectile) &&
            first_block(ctx, origin, body, RayPurpose::projectile)) return {};
        return static_cast<float>(force * std::sqrt((5. - std::sqrt(d2)) / 5.));
    };
    const auto low = contracts::block_of({origin.x - 5., origin.y - 5., origin.z - 5.});
    const auto high = contracts::block_of({origin.x + 5., origin.y + 5., origin.z + 5.});
    for (const auto id : ctx.entities_in_cells(low, high)) {
        const auto* body = ctx.peek_entity(id);
        if (!body || !animal::accepts_arrow(*body)) continue;
        const auto box = entity_box(*body);
        if (const auto amount = damage_at(body->position, box.max_y - box.min_y))
            (void)hit_creature_firework(ctx, *body, rocket, *amount);
    }
    for (const auto& p : ctx.presences()) {
        if (p.spectator || (payload.attached && p.player == payload.owner)) continue;
        const auto box = player::body(p.position, ctx.player_pose(p.player));
        if (const auto amount = damage_at(p.position, box.max_y - box.min_y))
            hit_player_firework(ctx, p.player, rocket, *amount);
    }
}
} // namespace circuit::gameplay::detail

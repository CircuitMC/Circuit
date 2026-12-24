// SPDX-License-Identifier: AGPL-3.0-only
#include "fishing.hpp"
#include <circuit/contracts/fishing.hpp>
#include "block_ray.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include "precipitation.hpp"
#include "projectile_contact.hpp"
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;

// The 5 x 5 fishing area may contain air over water. Each horizontal
// layer must be uniform. Lily pads count as air, water plants as water.
bool open_water(RuleContext& ctx, BlockPos center) {
    bool surface = false;
    for (int y = -1; y <= 2; ++y) {
        std::optional<bool> air;
        for (int x = -2; x <= 2; ++x)
            for (int z = -2; z <= 2; ++z) {
                const auto s = ctx.block({center.x + x, center.y + y, center.z + z});
                if (s.is_unloaded()) return false;
                bool above = s.is_air();
                if (s.is(BlockType::other)) {
                    const auto id = registry::block_of(s.registry_state());
                    above = id && registry::game_name(*id) == "lily_pad";
                }
                if (above) {
                    if (y == -1) return false;
                } else if (surface || !holds_water_fluid(s) ||
                           (s.is(BlockType::water) && s != blocks::water_source()) ||
                           !physics::collision_boxes(s, ctx.bundle().schema.content_release).empty()) return false;
                if (air && *air != above) return false;
                air = above;
            }
        surface = *air;
    }
    return true;
}

float water_height(RuleContext& ctx, BlockPos cell) {
    const auto state = ctx.block(cell);
    if (state.is_unloaded() || !holds_water_fluid(state)) return 0;
    const auto above = ctx.block({cell.x, cell.y + 1, cell.z});
    if (!above.is_unloaded() && holds_water_fluid(above)) return 1;
    return state.is(BlockType::water) ? fluid_height(state, above) : 8.f / 9;
}

void bite(RuleContext& ctx, Entity& e, LevelRandom& random, BlockPos cell) {
    auto& line = e.fishing();
    if (line.nibble) {
        if (!--line.nibble) line.open_water = true;
        return;
    }
    if (!line.wait && !line.approach) {
        const int pause = 100 + random.next_int(501) - 100 * line.lure;
        // Lure can skip the wait, even with a command-supplied level.
        line.wait = static_cast<std::uint16_t>(std::max(1, pause));
        line.open_water = true;
        return;
    }
    const BlockPos sky{cell.x, cell.y + 1, cell.z};
    int speed = 1;
    if (random.next_float() < .25f && climate::rain_at(ctx, sky)) ++speed;
    if (random.next_float() < .5f) {
        const auto top = climate::surface(ctx, sky);
        if (!top || *top > sky.y) --speed;
    }
    if (line.wait) {
        line.wait = static_cast<std::uint16_t>(std::max(0, line.wait - speed));
        if (!line.wait) {
            line.angle = random.next_float() * 360;
            line.approach = static_cast<std::uint16_t>(20 + random.next_int(61));
        }
        return;
    }
    line.approach = static_cast<std::uint16_t>(std::max(0, line.approach - speed));
    if (line.approach) {
        const auto x = random.next_float();
        line.angle += (x - random.next_float()) * 9.19f;
        return;
    }
    const auto x = random.next_float();
    projectile_sound(ctx, TraceKind::fishing_bite, e.id, e.position, 1 + (x - random.next_float()) * .4f);
    ctx.record(TraceKind::fishing_particles, cell, contracts::double_bits(e.position.x),
               contracts::double_bits(e.position.y), contracts::double_bits(e.position.z));
    line.nibble = static_cast<std::uint16_t>(20 + random.next_int(21));
}

// Surface entry uses the position and motion at the start of the
// turn. An exposed bobber can cross the waterline many times.
void splash(RuleContext& ctx, Entity& e, BlockPos cell, float depth) {
    auto& line = e.fishing();
    const bool wet = depth > 0 && e.position.y + .001 < static_cast<double>(cell.y) + depth;
    const bool entering = wet && !line.submerged;
    line.submerged = wet;
    if (!entering) return;
    auto random = own_random(e);
    const auto x = random.next_float();
    const float pitch = 1.f + (x - random.next_float()) * .4f;
    const auto v = e.velocity;
    const float volume = std::min(1.f, .2f * static_cast<float>(std::sqrt(.2 * (v.x * v.x + v.z * v.z) + v.y * v.y)));
    const auto words = (std::uint64_t{std::bit_cast<std::uint32_t>(volume)} << 32) | std::bit_cast<std::uint32_t>(pitch);
    ctx.record(TraceKind::fishing_splash, cell, e.id.value, words, contracts::contact_position::encode(1, e.position));
    keep_random(e, random);
}

void bob(RuleContext& ctx, Entity& e, BlockPos cell, float depth) {
    auto& line = e.fishing();
    auto random = own_random(e);
    auto& v = e.velocity;
    double offset = e.position.y + v.y - (static_cast<double>(cell.y) + depth);
    if (std::abs(offset) < .01) offset = offset < 0 ? -.1 : .1;
    v = {.9 * v.x, v.y - offset * random.next_float() * .2, .9 * v.z};
    if (line.approach || line.nibble)
        line.open_water = line.open_water && line.out_of_water < 10 && open_water(ctx, cell);
    if (depth > 0) {
        if (line.out_of_water) --line.out_of_water;
        if (line.nibble) {
            const auto u = random.next_float();
            v.y -= .4 * u * u;
        }
        bite(ctx, e, random, cell);
    } else if (line.out_of_water < 10) ++line.out_of_water;
    keep_random(e, random);
}

std::optional<Vec3> attachment(RuleContext& ctx, const FishingPayload& line) {
    Vec3 feet;
    physics::Aabb box;
    if (line.target.value) {
        const auto* e = ctx.peek_entity(line.target);
        if (!e || !fishing_target(*e) || !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(e->position))))
            return {};
        feet = e->position;
        box = entity_box(*e);
    } else {
        const auto p = ctx.presence_of(line.target_player);
        const auto* inv = ctx.peek_player(line.target_player);
        if (!p || p->spectator || !inv || !inv->avatar || inv->avatar->dimension != ctx.dimension() ||
            inv->avatar->living.dead || inv->avatar->living.health <= 0) return {};
        feet = p->position;
        box = player::body(feet, ctx.player_pose(line.target_player));
    }
    feet.y += .8 * (box.max_y - box.min_y);
    return feet;
}

void follow(RuleContext& ctx, Entity& e) {
    auto& line = e.fishing();
    const auto at = attachment(ctx, line);
    if (!at) {
        line.target = {};
        line.target_player = {};
        line.state = FishingState::flying;
        return;
    }
    e.velocity = {};
    e.on_ground = false;
    // A teleported player can arrive before the column does. The hook
    // waits where it is and follows as soon as it has a place to go.
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(*at)))) return;
    // The first turn after contact stops the line at the end of its
    // trajectory. The following turn starts following the target.
    if (line.state == FishingState::hooked)
        projectile::moved(ctx, e.id, e.position, *at);
    else line.state = FishingState::hooked;
}

void sweep(RuleContext& ctx, Entity& e) {
    const auto start = e.position;
    const auto v = e.velocity;
    const Vec3 end{start.x + v.x, start.y + v.y, start.z + v.z};
    const auto block = first_block(ctx, start, end, RayPurpose::projectile);
    if (const auto contact = projectile::nearest_target(ctx, e, block ? block->fraction : 1.)) {
        e.fishing().target = contact->animal;
        e.fishing().target_player = contact->player;
    }
}
} // namespace

bool fishing_target(const Entity& e) {
    return !e.returns && (e.kind == EntityKind::item || e.kind == EntityKind::boat ||
                          e.kind == EntityKind::minecart || animal::accepts_arrow(e));
}

void run_fishing(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    auto& line = e.fishing();
    const auto* owner = ctx.peek_player(line.owner);
    if (!owner || !ctx.presence_of(line.owner) || !line_held(*owner, e.position) ||
        owner->avatar->dimension != ctx.dimension() || (e.on_ground && ++line.ground_ticks == 1200)) {
        discard_line(ctx, id, e.position);
        return;
    }
    if (!e.on_ground) line.ground_ticks = 0;
    if (!line.left_owner && !entity_box(e).expand_towards(e.velocity.x, e.velocity.y, e.velocity.z)
            .inflate(1, 1, 1).intersects(player::body(owner->avatar->position, ctx.player_pose(line.owner))))
        line.left_owner = true;
    if (line.attached()) return follow(ctx, e);
    const auto start = e.position;
    const auto cell = contracts::block_of(start);
    const auto depth = water_height(ctx, cell);
    auto& v = e.velocity;
    splash(ctx, e, cell, depth);
    if (line.state == FishingState::flying) {
        if (depth > 0) {
            line.state = FishingState::bobbing;
            v = {v.x * .3, v.y * .2, v.z * .3};
            return;
        }
        sweep(ctx, e);
    } else bob(ctx, e, cell, depth);
    // On 1.21.8 a resting hook alternates between a braking turn and
    // a downward collision. Only the latter costs two points on reel.
    if (depth == 0 && !(ctx.bundle().protocol == 772 && e.on_ground)) v.y -= .03;
    auto next = start;
    const auto before = v;
    e.on_ground = move_entity(ctx, next, v, .25, .25, &e);
    if (line.state == FishingState::flying && (e.on_ground || v.x != before.x || v.z != before.z)) v = {};
    if (v == Vec3{}) {
        line.yaw *= .8f;
        line.pitch *= .8f;
    } else projectile::aim(line, v);
    v = {v.x * .92, v.y * .92, v.z * .92};
    if (!contracts::within_border(next) || !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(next)))) {
        discard_line(ctx, id, start);
        return;
    }
    projectile::moved(ctx, id, start, next);
}
} // namespace circuit::gameplay::detail

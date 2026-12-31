// SPDX-License-Identifier: AGPL-3.0-only
#include "criteria.hpp"
#include "cat.hpp"
#include "body_candidates.hpp"
#include "creeper.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "monster_habitat.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;

double apart(Vec3 p, Vec3 q) {
    const double x = q.x - p.x, y = q.y - p.y, z = q.z - p.z;
    return x*x + y*y + z*z;
}

Vec3 away(Vec3 start, Vec3 from) {
    const auto x = start.x - from.x, z = start.z - from.z;
    const auto distance = std::hypot(x, z);
    return distance > .001 ? Vec3{start.x + 8*x / distance, start.y, start.z + 8*z / distance} :
                            Vec3{start.x + 8., start.y, start.z};
}

bool relocate(RuleContext& ctx, Entity& body, Vec3 owner) {
    const auto anchor = contracts::block_of(owner);
    const auto size = ground_body(body);
    auto random = own_random(body);
    for (int trial = 0; trial < 10; ++trial) {
        const int x = random.next_int(7) - 3, y = random.next_int(3) - 1, z = random.next_int(7) - 3;
        if (std::abs(x) < 2 && std::abs(z) < 2) continue;
        Vec3 feet{anchor.x + x + .5, static_cast<double>(anchor.y + y), anchor.z + z + .5};
        if (!contracts::within_border(feet) || !ctx.world().contains_position_y(feet.y) ||
            !ctx.world().contains_position_y(feet.y - 1.)) continue;
        const auto cell = contracts::block_of(feet);
        if (!ctx.chunk_generation(contracts::chunk_of(cell))) continue;
        const auto below = ctx.block(cell.relative(contracts::Direction::down));
        if (below.is_unloaded() || !is_solid(below) || holds_water_fluid(below)) continue;
        if (!spawning::spawn_space(ctx, physics::box_at(feet, size.width, size.height), false)) continue;
        const auto from = contracts::chunk_of(contracts::block_of(body.position)), to = contracts::chunk_of(cell);
        if (from != to)
            ctx.record(contracts::TraceKind::entity_changed_chunk, cell, body.id.value, contracts::pack_chunk(from), contracts::pack_chunk(to));
        ctx.relocate_entity(body.id, feet);
        body.fall_distance = 0;
        keep_random(body, random);
        return true;
    }
    keep_random(body, random);
    return false;
}

bool ready(const Entity& body) {
    if (body.kind != EntityKind::cat || !body.mob().health || body.mob().no_ai || body.returns) return false;
    const auto& p = body.mob().cat().profile;
    return p.owner && !p.sitting && !p.age && p.in_love;
}

void start_cooldown(Entity& body) {
    auto& c = body.mob().edit_cat();
    c.profile.age = 6000;
    c.profile.in_love = 0;
    c.courtship = 0;
    c.mate = {};
}

std::optional<Vec3> court(RuleContext& ctx, Entity& body) {
    auto& cat = body.mob().edit_cat();
    const Entity* other{};
    double best = 64.;
    for (auto id : entities_intersecting(ctx, entity_box(body).inflate(8., 8., 8.))) {
        const auto* candidate = ctx.peek_entity(id);
        if (!candidate || id == body.id || !ready(*candidate) ||
            (cat.mate != entity::Uuid{} && cat.mate != candidate->uuid)) continue;
        const auto d = apart(body.position, candidate->position);
        if (d > best || (other && d == best && id > other->id)) continue;
        best = d;
        other = candidate;
    }
    if (!other) {
        cat.courtship = 0;
        cat.mate = {};
        return {};
    }
    cat.mate = other->uuid;
    const auto target = other->position;
    // An adjacent pair activated together had a kitten aged -23999 and parents
    // at 5998 and 5999 on step 59 in both releases.
    if (cat.courtship < 58) ++cat.courtship;
    if (cat.courtship < 58 || best >= 9.) return target;
    // Up to seven points split into at most three orbs plus the kitten.
    const bool loot = ctx.game_rule("doMobLoot") != 0;
    if (!ctx.final_ids() || !ctx.can_spawn_linked(loot ? 4 : 1)) return target;
    const auto second = other->mob().cat().profile;
    const auto partner = other->id;
    Entity kitten{EntityKind::cat};
    kitten.position = body.position;
    auto random = own_random(body);
    auto& child = kitten.mob().edit_cat().profile;
    child.age = -24000;
    child.owner = cat.profile.owner;
    child.variant = random.next_int(2) ? cat.profile.variant : second.variant;
    child.collar = random.next_int(2) ? cat.profile.collar : second.collar;
    keep_random(kitten, LevelRandom(random.next_long()));
    const auto reward = loot ? 1 + random.next_int(7) : 0;
    keep_random(body, random);
    const auto cause = cat.profile.love_cause.value_or(second.love_cause.value_or(contracts::PlayerKey{}));
    start_cooldown(body);
    start_cooldown(*ctx.entity(partner));
    ctx.record(TraceKind::cat_status, contracts::block_of(body.position), body.id.value, 18);
    const auto id = ctx.spawn_entity(kitten);
    record_spawn(ctx, id, kitten);
    if (cause != contracts::PlayerKey{} && ctx.presence_of(cause)) {
        statistics::award(ctx, ctx.player(cause), "minecraft:animals_bred");
        auto fact = criteria::about("minecraft:bred_animals", kitten);
        criteria::parents(fact, body, *ctx.peek_entity(partner));
        ctx.credit(cause, std::move(fact));
    }
    if (reward) award_experience(ctx, kitten.position, reward);
    return {};
}

bool tempting(const contracts::ItemStack& stack) {
    return stack.item == items::cod || stack.item == items::salmon;
}

std::optional<Vec3> wild(RuleContext& ctx, Entity& body, bool following) {
    auto& cat = body.mob().edit_cat();
    std::optional<Vec3> food, threat;
    double close = 36., reach = 100.;
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const auto d = apart(body.position, p.position);
        if (d > reach && d > close) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->held > 8 ||
            inv->avatar->dimension != ctx.dimension()) continue;
        // A player five blocks away can scare an unapproached cat
        // even when holding raw fish. Preserve an established lure.
        if ((!following || cat.flee_ticks) && inv->avatar->game_mode != 1 && d < close) {
            threat = p.position;
            close = d;
        }
        if (tempting(inv->slots[contracts::hotbar_first + inv->avatar->held]) ||
            tempting(inv->slots[contracts::offhand_slot])) {
            if (d < reach) {
                food = p.position;
                reach = d;
            }
        }
    }
    if (!threat && food && !cat.flee_ticks) {
        cat.crouching = true;
        return reach <= 6.25 ? body.position : *food;
    }
    if (!threat) return {};
    cat.sprinting = true;
    return away(body.position, *threat);
}
} // namespace

bool relocate_companion(RuleContext& ctx, Entity& body, Vec3 owner) {
    return !body.leash() && !ctx.vehicle_of(body.id).value && relocate(ctx, body, owner);
}

std::optional<Vec3> cat_turn(RuleContext& ctx, Entity& body) {
    auto& m = body.mob();
    auto& cat = m.edit_cat();
    auto& p = cat.profile;
    if (p.age < 0) ++p.age;
    else if (p.age > 0) --p.age;
    if (p.age) p.in_love = 0;
    else if (p.in_love) --p.in_love;
    if (m.no_ai) return {};
    const bool following = cat.crouching;
    cat.crouching = cat.sprinting = false;
    if (cat.flee_ticks) --cat.flee_ticks;
    cat.sitting_pose = p.owner && p.sitting && body.on_ground && !water_at(ctx, entity_box(body)).inside;
    if (cat.sitting_pose) return {};
    if (ready(body)) return court(ctx, body);
    cat.mate = {};
    cat.courtship = 0;
    if (!p.owner) return wild(ctx, body, following);
    const auto owner = ctx.presence_of(*p.owner);
    if (!owner || owner->spectator || p.sitting) {
        cat.follow_delay = 0;
        return {};
    }
    const auto d = apart(body.position, owner->position);
    if (d < (cat.follow_delay ? 25. : 100.)) {
        cat.follow_delay = 0;
        return {};
    }
    if (cat.follow_delay) --cat.follow_delay;
    if (!cat.follow_delay) {
        cat.follow_delay = 10;
        if (d >= 144. && relocate_companion(ctx, body, owner->position)) {
            cat.follow_delay = 0;
            return {};
        }
    }
    m.head_yaw = arrow_angle(owner->position.x - body.position.x, owner->position.z - body.position.z) - 90.f;
    return owner->position;
}

std::optional<Vec3> avoid_predator(RuleContext& ctx, const Entity& creeper) {
    const auto feared = creeper.spider_family() ? EntityKind::armadillo : EntityKind::cat;
    double best = 36.;
    const Entity* closest{};
    for (auto id : fixed_bodies_intersecting(ctx, entity_box(creeper).inflate(6., 3., 6.))) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->kind != feared || !other->mob().health || other->returns) continue;
        const auto d = apart(creeper.position, other->position);
        if (d > best || (closest && d == best && closest->id < id)) continue;
        closest = other;
        best = d;
    }
    if (closest) return away(creeper.position, closest->position);
    return {};
}
} // namespace circuit::gameplay::detail

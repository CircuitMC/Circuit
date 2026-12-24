// SPDX-License-Identifier: AGPL-3.0-only
#include "spells.hpp"
#include "creeper.hpp"
#include "internal.hpp"
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::spells {
using namespace contracts;
namespace {
constexpr auto pi = std::numbers::pi_v<float>;

// A fang can rise through a partial shape. Search each column separately
// from above the higher combatant down to one below the lower one.
bool surface(RuleContext& ctx, Vec3& point, double bottom) {
    if (!within_border(point)) return false;
    auto at = block_of(point);
    if (!ctx.chunk_generation(chunk_of(at))) return false;
    const auto shape = ctx.world();
    for (; at.y >= std::floor(bottom) - 1.; --at.y) {
        if (!shape.contains_y(at.y - 1)) continue;
        const auto below = ctx.block(at.relative(Direction::down));
        if (below.is_unloaded() || !face_sturdy(ctx, below, Direction::up)) continue;
        // The highest block still carries a fang.
        const auto state = shape.contains_y(at.y) ? ctx.block(at) : blocks::air();
        if (state.is_unloaded()) return false;
        double top{};
        for (const auto& box : physics::collision_boxes(state, ctx.bundle().schema.content_release))
            top = std::max(top, double(box.max_y));
        point.y = at.y + top;
        return entity_level(ctx, point.y);
    }
    return false;
}
} // namespace

std::vector<Tooth> pattern(Vec3 origin, Vec3 target) {
    const auto x = target.x - origin.x, y = target.y - origin.y, z = target.z - origin.z;
    const auto angle = static_cast<float>(std::atan2(z, x));
    std::vector<Tooth> teeth;
    teeth.reserve(16);
    const auto add = [&](float direction, double radius, int delay) {
        const Vec3 feet{origin.x + radius * std::cos(direction), std::max(origin.y, target.y) + 1.,
                        origin.z + radius * std::sin(direction)};
        teeth.push_back({feet, direction * (180.f / pi), delay});
    };
    if (x*x + y*y + z*z < 9.) {
        for (int i = 0; i < 5; ++i) add(angle + i * 2.f * pi / 5.f, 1.5, 0);
        for (int i = 0; i < 8; ++i) add(angle + 2.f * pi / 5.f + i * pi / 4.f, 2.5, 3);
    } else {
        for (int i = 0; i < 16; ++i) add(angle, (i + 1) * 1.25, i);
    }
    return teeth;
}

void attack(RuleContext& ctx, const Entity& caster, Vec3 target) {
    const auto owner = caster.uuid;
    const auto origin = caster.position;
    std::vector<Entity> pending;
    for (auto tooth : pattern(origin, target)) {
        if (!surface(ctx, tooth.foot, std::min(origin.y, target.y))) continue;
        auto& fang = pending.emplace_back(EntityKind::evoker_fangs);
        fang.position = tooth.foot;
        fang.last_tick = ctx.now();
        auto& j = fang.fangs();
        j.owner = owner;
        j.yaw = tooth.yaw;
        j.warmup = tooth.delay;
        j.fire = ctx.bundle().protocol == 769 ? -1 : 0;
    }
    if (pending.empty() || !ctx.can_spawn_linked(pending.size())) return;
    for (const auto& e : pending) record_spawn(ctx, ctx.spawn_entity(e), e);
}

void summon(RuleContext& ctx, Entity& caster) {
    if (!ctx.can_spawn_linked(3)) return;
    const auto home = block_of(caster.position);
    const auto owner = caster.uuid;
    auto random = own_random(caster);
    std::vector<Entity> pending;
    for (int i = 0; i < 3; ++i) {
        const BlockPos anchor{home.x + random.next_int(5) - 2, home.y + 1, home.z + random.next_int(5) - 2};
        const auto life = (30 + random.next_int(90)) * 20;
        if (!within_border(anchor) || !entity_level(ctx, anchor.y) || !ctx.chunk_generation(chunk_of(anchor)))
            continue;
        auto& vex = pending.emplace_back(EntityKind::vex);
        vex.position = {anchor.x + .5, double(anchor.y), anchor.z + .5};
        vex.last_tick = ctx.now();
        prepare_hostile_mob(ctx, vex);
        auto& role = std::get<VexData>(vex.mob().edit_equipped().profile.data);
        role.owner = {owner.high, owner.low};
        role.bound = anchor;
        role.life = life;
    }
    keep_random(caster, random);
    for (const auto& e : pending) record_spawn(ctx, ctx.spawn_entity(e), e);
}
} // namespace circuit::gameplay::detail::spells

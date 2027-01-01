// SPDX-License-Identifier: AGPL-3.0-only
#include "wither.hpp"
#include "guided.hpp"
#include "focus.hpp"
#include "entity_bearing.hpp"
#include <cmath>
#include <numbers>
#include "creeper_hit.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <array>

namespace circuit::gameplay::detail::wither {
using namespace contracts;

bool can_break(BlockState s) {
    if (s.is_air() || s.is_unloaded()) return false;
    const auto state = physics::registry_state_of(s);
    if (!state) return false;
    const auto index = registry::block_of(*state);
    if (!index) return false;
    // Union of both wither_immune tags. Test blocks only exist on 772.
    constexpr std::array<std::string_view, 15> protected_blocks{
        "barrier", "bedrock", "end_portal", "end_portal_frame", "end_gateway", "command_block",
        "repeating_command_block", "chain_command_block", "structure_block", "jigsaw", "moving_piston",
        "light", "reinforced_deepslate", "test_block", "test_instance_block"};
    const auto name = registry::game_name(*index);
    return std::ranges::find(protected_blocks, name) == protected_blocks.end();
}

namespace {
void clear_space(RuleContext& ctx, BlockPos foot, bool silent) {
    if (!ctx.game_rule("mobGriefing")) return;
    bool broken{};
    for (int x = -1; x <= 1; ++x) {
        for (int z = -1; z <= 1; ++z) {
            for (int y = 0; y < 4; ++y) {
                const BlockPos p{foot.x + x, foot.y + y, foot.z + z};
                if (!within_border(p) || !ctx.world().contains_y(p.y) || !ctx.chunk_generation(chunk_of(p))) continue;
                const auto old = ctx.block(p);
                if (!can_break(old)) continue;
                ctx.record(TraceKind::level_event, p, 2001, old.raw());
                destroy_block(ctx, p, false);
                broken = true;
            }
        }
    }
    if (broken && !silent) ctx.record(TraceKind::level_event, foot, 1022);
}
} // namespace

// Called before advancing the shared living clock. A blast or block
// loot can grow the entity store, invalidating actor and all its fields.
void advance(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    if (!m.health || m.no_ai) return;
    auto& gear = m.edit_equipped();
    auto& charge = std::get<WitherData>(gear.profile.data).invulnerable;
    const auto tick = actor.tick_count + 1;
    if (charge) {
        if (!(tick % 10)) m.health = std::min(actor.maximum_health(), m.health + 10.f);
        if (!--charge) {
            const Entity source = actor;
            detonate_wither(ctx, source);
        }
        return;
    }
    if (!(tick % 20)) m.health = std::min(actor.maximum_health(), m.health + 1.f);
    auto& aim = gear.aim.edit();
    if (aim.break_delay && !--aim.break_delay) clear_space(ctx, block_of(actor.position), m.silent);
}

std::optional<Vec3> attack(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    auto& gear = m.edit_equipped();
    if (std::get<WitherData>(gear.profile.data).invulnerable) return {};
    auto& aim = gear.aim.edit();
    auto random = own_random(actor);
    struct Shot { Vec3 from, to; bool blue; };
    std::array<Shot, 5> volley{};
    std::size_t shots{};
    const auto base = actor.position;
    const auto head = focus::select(ctx, actor, aim.target[0], 40., true);
    if (head) {
        focus::look(actor, *head, 3.);
        aim.target[0] = head->identity;
        if (!aim.delay[0]) aim.delay[0] = 40;
        else if (!--aim.delay[0] && head->square <= 400.) {
            volley[shots++] = {{base.x, base.y + 3., base.z}, head->at(head->eyes * .5), random.next_float() < .001f};
            aim.delay[0] = 40;
        }
    } else {
        aim.target[0] = {};
        aim.delay[0] = 0;
    }
    // Each lateral head has its own look and fire clocks. A newly
    // acquired target is visible in metadata before the first shot.
    for (int side = 1; side <= 2; ++side) {
        auto& delay = aim.delay[side];
        if (delay && --delay) continue;
        delay = 10 + random.next_int(10);
        auto& idle = aim.idle[side - 1];
        const auto angle = (m.yaw + (side - 1) * 180.) * std::numbers::pi / 180.;
        const Vec3 from{base.x + std::cos(angle) * 1.3, base.y + 2.2, base.z + std::sin(angle) * 1.3};
        if (ctx.difficulty() >= 2 && idle++ > 15) {
            volley[shots++] = {from, {base.x + random.next_double() * 20. - 10.,
                                      base.y + random.next_double() * 10. - 5.,
                                      base.z + random.next_double() * 20. - 10.}, true};
            idle = 0;
        }
        auto& previous = aim.target[side];
        if (previous) {
            if (const auto other = focus::select(ctx, actor, previous, 30., false)) {
                volley[shots++] = {from, other->at(other->eyes * .5), false};
                delay = 40 + random.next_int(20);
                idle = 0;
            } else previous = {};
        } else if (const auto other = focus::select(ctx, actor, {}, 20., true)) previous = other->identity;
    }
    keep_random(actor, random);
    if (shots) {
        const Entity shooter = actor;
        for (std::size_t i = 0; i < shots; ++i) {
            const auto& shot = volley[i];
            guided::shoot(ctx, shooter, shot.from, shot.to, {}, shot.blue);
        }
    }
    return head ? std::optional{head->feet} : std::nullopt;
}

void steer(Entity& actor, Vec3& speed, std::optional<Vec3> target) {
    speed.y *= .6;
    if (target) {
        if (actor.position.y < target->y + (actor.mob().health > 150.f ? 5. : 0.)) {
            speed.y = std::max(0., speed.y);
            speed.y += (.5 - speed.y) * .6;
        }
        const auto dx = target->x - actor.position.x, dz = target->z - actor.position.z;
        if (const auto distance = std::hypot(dx, dz); distance > 3.) {
            speed.x += (.5 * dx / distance - speed.x) * .6;
            speed.z += (.5 * dz / distance - speed.z) * .6;
        }
    }
    if (speed.x*speed.x + speed.z*speed.z > .05)
        actor.mob().yaw = arrow_angle(speed.x, speed.z) - 90.f;
}


} // namespace circuit::gameplay::detail::wither

// SPDX-License-Identifier: AGPL-3.0-only
#include "enderman_attention.hpp"
#include "creeper_hit.hpp"
#include "enderman.hpp"
#include "internal.hpp"
#include "precipitation.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::enderman {
using contracts::PlayerKey;

bool looking(const PlayerInventory& player, Vec3 eyes, Vec3 target) noexcept {
    if (!player.avatar || player.slots[5].item == items::carved_pumpkin) return false;
    const auto x = target.x - eyes.x, y = target.y - eyes.y, z = target.z - eyes.z;
    const auto range = std::sqrt(x * x + y * y + z * z);
    if (!(range > 0.)) return false;
    constexpr double radians = std::numbers::pi / 180.;
    const auto yaw = player.avatar->yaw * radians, pitch = player.avatar->pitch * radians;
    // At a horizontal separation of five, 5 degrees yaw is inside the
    // cone on both sides and 6 degrees is outside. The cone narrows with distance.
    const auto along = std::cos(pitch) * (z * std::cos(yaw) - x * std::sin(yaw)) - y * std::sin(pitch);
    return along > range - .025;
}

bool accepts(const GroundMobPayload& m, PlayerKey key, bool watching) noexcept {
    return watching || m.angry_at == key || (m.activity.target == key && !m.enderman.gaze_ticks);
}

void disengage(GroundMobPayload& m) noexcept {
    m.enderman = {.carried = m.enderman.carried, .restored_hurt = m.enderman.restored_hurt};
    m.activity.target = {};
    m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
}

bool attend(Entity& actor, const std::optional<Presence>& focus, bool watching, bool seen, double squared) {
    auto& m = actor.mob();
    auto& state = m.enderman;
    auto& a = m.activity;
    if (!focus || (!seen && a.unseen >= 60)) {
        disengage(m);
        if (m.anger_time && !--m.anger_time) m.angry_at = {};
        return false;
    }
    const auto key = focus->player;
    if (a.target == PlayerKey{}) {
        a.target = key;
        state.stared = watching;
        if (m.angry_at != key) {
            // The two phases of the goal scheduler produce four and
            // five visible steps, respectively, including this step.
            state.gaze_ticks = static_cast<std::uint8_t>(4 - ((actor.id.value ^ actor.tick_count) & 1));
            return false;
        }
    }
    if (state.gaze_ticks) {
        if (!watching) {
            disengage(m);
            return false;
        }
        if (--state.gaze_ticks) return false;
        state.aggressive = true;
        a.search_delay = squared <= 256. ? 8 : 0;
        return false;
    }
    if (m.angry_at != key) {
        auto random = own_random(actor);
        m.anger_time = static_cast<std::uint16_t>(400 + random.next_int(401));
        keep_random(actor, random);
        m.angry_at = key;
    }
    state.aggressive = true;
    if (watching && squared <= 256.) {
        a.waypoint = a.unseen = 0;
        a.search_delay = 8;
    } else if (a.search_delay) --a.search_delay;
    if (!watching && squared > 256.) {
        if (state.chase_ticks < 30) ++state.chase_ticks;
    } else state.chase_ticks = 0;
    return !a.search_delay || !seen;
}

void react(RuleContext& ctx, EntityId id) {
    const auto* actor = ctx.peek_entity(id);
    if (!actor || !actor->mob().health) return;
    const auto feet = actor->position;
    const auto cell = contracts::block_of(feet);
    const bool wet = water_at(ctx, entity_box(*actor)).inside || climate::rain_at(ctx, cell);
    if (wet && !actor->mob().invulnerable) {
        namespace cue = contracts::animal_arrow_event;
        expose_hostile_mob(ctx, id, TraceKind::animal_environment_hurt, 1.f,
                           cue::environment_flags(cue::Environment::drown));
        actor = ctx.peek_entity(id);
        if (!actor || !actor->mob().health) return;
    }
    if (actor->mob().no_ai) return;
    handle_block(ctx, id);
    actor = ctx.peek_entity(id);
    if (!actor || !actor->mob().health) return;
    const auto& m = actor->mob();
    const auto eyes = contracts::block_of({actor->position.x, actor->position.y + 2.55f, actor->position.z});
    // Do not query unknown light or substitute the daytime of another dimension.
    if (actor->tick_count >= 600 && ctx.dimension() == contracts::DimensionId::overworld &&
        ctx.sky().darken < 4 && ctx.world().contains_y(eyes.y) &&
        ctx.spawn_light_ready(contracts::chunk_of(eyes)) && ctx.sky_light(eyes) == 15) {
        auto random = own_random(*actor);
        const bool leave = random.next_int(100) == 0;
        auto& current = *ctx.entity(id);
        keep_random(current, random);
        if (leave) {
            disengage(current.mob());
            (void)teleport(ctx, id);
            return;
        }
    }
    const auto target = ctx.presence_of(m.activity.target);
    if (!target || !m.enderman.aggressive) return;
    const auto p = target->position;
    const auto here = actor->position;
    const auto x = p.x - here.x, y = p.y - here.y, z = p.z - here.z;
    if (m.enderman.chase_ticks == 30) {
        if (teleport(ctx, id, p)) ctx.entity(id)->mob().enderman.chase_ticks = 0;
    } else if (m.activity.search_delay == 8 && x*x + y*y + z*z < 16.) {
        (void)teleport(ctx, id);
    }
}
} // namespace circuit::gameplay::detail::enderman

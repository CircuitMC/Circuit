// SPDX-License-Identifier: AGPL-3.0-only
#include "slime.hpp"
#include "internal.hpp"
#include <circuit/gameplay/animal_motion.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {

void slime_sound(RuleContext& ctx, Entity& actor, contracts::slime_sound::Action action, contracts::Vec3 at) {
    using contracts::slime_sound::Action;
    const auto& m = actor.mob();
    if (m.silent) return;
    const bool magma = actor.kind == EntityKind::magma_cube;
    const auto descriptor = contracts::slime_sound::pack(m.slime.size, magma, action);
    auto random = own_random(actor);
    const auto first = random.next_float();
    float pitch = 1.f + (first - random.next_float()) * .2f;
    if (action == Action::land) pitch /= .8f;
    if (action == Action::jump) pitch *= m.slime.size == 1 ? 1.4f : .8f;
    keep_random(actor, random);
    projectile_sound(ctx, contracts::TraceKind::slime_sound, EntityId{descriptor}, at, pitch);
}

void steer_slime(RuleContext& ctx, Entity& actor, float base, contracts::Vec3& motion, bool fluid, bool pursuing) {
    auto& m = actor.mob();
    auto& state = m.slime;
    const bool magma = actor.kind == EntityKind::magma_cube;
    const bool walking = actor.tick_count == 1 || ((actor.tick_count ^ actor.id.value) & 1) == 0;
    auto random = own_random(actor);
    if (!pursuing && (actor.on_ground || fluid)) {
        if (!state.turn_delay) {
            m.head_yaw = static_cast<float>(random.next_int(360));
            state.turn_delay = static_cast<std::uint8_t>(40 + random.next_int(60));
        } else --state.turn_delay;
    }
    const float limit = pursuing ? 10.f : 90.f;
    m.yaw = std::fmod(m.yaw + std::clamp(std::remainder(m.head_yaw - m.yaw, 360.f), -limit, limit) + 360.f, 360.f);
    const auto effects = AnimalMotionEffects::read(actor.animal_effects(), 0,
                                                  actor.contact.frost_modifier ? actor.frozen_ticks : 0)
                             .leaping(actor.attribute(contracts::AttributeKey::jump_strength, .42f));
    bool jump{};
    if (fluid && random.next_float() < .8f) motion.y += magma ? .22f + .05f * state.size : .04f;
    if (walking && actor.on_ground) {
        if (state.jump_delay) --state.jump_delay;
        if (!state.jump_delay) {
            auto delay = 10 + random.next_int(20);
            if (magma) delay *= 4;
            if (pursuing && slime_damage(actor)) delay /= 3;
            state.jump_delay = static_cast<std::uint8_t>(delay);
            motion.y = effects.jump_velocity() + (magma ? .1f * state.size : 0.f);
            jump = true;
        }
    }
    keep_random(actor, random);
    if (jump) slime_sound(ctx, actor, contracts::slime_sound::Action::jump, actor.position);
    if (!walking || (actor.on_ground && !jump)) return;
    const auto speed = effects.movement_speed(base);
    const float forward = std::min(1.f, ctx.bundle().protocol == 769 ? speed * .98f : speed);
    const double thrust = static_cast<double>(forward) * (actor.on_ground ? speed : .02f);
    const float angle = m.yaw * (std::numbers::pi_v<float> / 180.f);
    motion.x -= thrust * table_sin(angle);
    motion.z += thrust * table_cos(angle);
}

} // namespace circuit::gameplay::detail

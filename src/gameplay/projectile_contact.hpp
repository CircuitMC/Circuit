// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "entity_bearing.hpp"
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>
#include <optional>

namespace circuit::gameplay::detail::projectile {
using contracts::Vec3;
inline constexpr double arrow_gravity = 0.05;
[[nodiscard]] inline double arrow_pull(const Entity& e) noexcept { return e.extra(EntityExtras::weightless) ? 0. : arrow_gravity; }
inline constexpr std::int32_t arrow_despawn_life = 1200;

Vec3 embedded_point(Vec3 at, Vec3 velocity);
void moved(RuleContext&, EntityId, Vec3 start, Vec3 to);
void remove(RuleContext&, EntityId, Vec3 at, RemovalReason);
// Leaves out what moves along with a piston's block at `mover`.
bool touches_blocks(RuleContext&, const physics::Aabb&, std::optional<BlockPos> mover = {});
void arrow_in_fire(RuleContext&, Vec3 at, std::int32_t& fire, bool with_lava);

// The owner's launch direction is already in the shot. During flight
// the arrow turns one fifth of the remaining angle, along the short arc.
void aim(auto& shot, Vec3 velocity) {
    const auto horizontal = std::hypot(velocity.x, velocity.z);
    if (horizontal == 0 && velocity.y == 0) return;
    const auto yaw = arrow_angle(velocity.z, velocity.x);
    const auto pitch = arrow_angle(horizontal, velocity.y);
    while (yaw - shot.yaw < -180.f) shot.yaw -= 360.f;
    while (yaw - shot.yaw >= 180.f) shot.yaw += 360.f;
    shot.yaw += (yaw - shot.yaw) * 0.2f;
    shot.pitch += (pitch - shot.pitch) * 0.2f;
}

struct Contact {
    double fraction;
    EntityId animal{};
    contracts::PlayerKey player{};
    std::uint8_t dragon_part{};
};

bool deflected(RuleContext&, Entity& projectile, EntityId target, float& yaw);
std::optional<Contact> nearest_target(RuleContext&, const Entity&, double limit);
} // namespace circuit::gameplay::detail::projectile

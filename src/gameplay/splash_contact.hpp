// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "block_ray.hpp"
#include <circuit/gameplay/physics.hpp>

namespace circuit::gameplay::detail {
// Both releases use the same initial search volume. Only 1.21.8
// measures the nearest gap between the two bodies inside this volume.
double splash_strength(unsigned protocol, contracts::Vec3 impact, contracts::Vec3 feet,
                       physics::Aabb target, bool direct) noexcept;

void break_splash(RuleContext&, const Entity&, contracts::Vec3 impact,
                  contracts::EntityId direct, contracts::PlayerKey player, const BlockIntersection* face);

void extinguish_splash(RuleContext&, contracts::BlockPos);

} // namespace circuit::gameplay::detail

namespace circuit::gameplay::animal {
bool hit_splash_animal(RuleContext&, const Entity& potion, contracts::EntityId victim, int damage);
} // namespace circuit::gameplay::animal

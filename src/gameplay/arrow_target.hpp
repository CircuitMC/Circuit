// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>
#include <optional>

namespace circuit::gameplay::detail {

struct ArrowPlayerHit {
    contracts::PlayerKey player;
    double fraction;
};

// The segment starts at arrow.position and ends at position + velocity.
// Fractions use that full segment even when a nearer block bounds the search.
std::optional<double> segment_entry(Vec3 origin, Vec3 delta, physics::Aabb target, double margin) noexcept;
double arrow_margin(const RuleContext&, const Entity& arrow) noexcept;
std::optional<double> arrow_intersection(const Entity& arrow, physics::Aabb target, double margin) noexcept;
std::optional<ArrowPlayerHit> first_arrow_player(RuleContext&, const Entity& arrow, double limit);

// Roll once for the closest target, after filtering and before applying damage.
// On rejection the projectile driver handles the bounce instead of consuming it.
int roll_arrow_damage(Entity& arrow);
void apply_arrow_effects(RuleContext&, Entity& victim, const Entity& arrow);
bool hit_arrow_player(RuleContext&, const Entity& arrow, contracts::PlayerKey victim,
                      contracts::Vec3 impact, int damage);

} // namespace circuit::gameplay::detail

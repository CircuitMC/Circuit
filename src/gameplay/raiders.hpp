// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ground_walk.hpp"
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::raiders {
[[nodiscard]] bool armed(const Entity&);
[[nodiscard]] bool prey(const Entity& actor, const Entity& other);
[[nodiscard]] bool occupied(const Entity&);
[[nodiscard]] bool stand(const Entity&, double distance);
[[nodiscard]] bool ranged(RuleContext&, Entity&, contracts::Vec3 target, double height);
[[nodiscard]] contracts::TraceKind swing(Entity&);
void hit(RuleContext&, const Entity& attacker, const Entity& victim, float damage, contracts::PlayerKey player = {});
[[nodiscard]] contracts::Vec3 toss(contracts::Vec3 origin, contracts::Vec3 target);
[[nodiscard]] bool block(RuleContext&, Entity& beast);
void wave(RuleContext&, const Entity& beast, contracts::PlayerKey player);
void advance(RuleContext&, Entity&);
[[nodiscard]] bool march(RuleContext&, Entity&, GroundWalker, contracts::Vec3&);
void lost_target(Entity&);
void follow(RuleContext&, Entity& vex);
void fly(RuleContext&, Entity& vex, std::optional<contracts::Vec3> target, contracts::Vec3& speed);
} // namespace circuit::gameplay::detail::raiders

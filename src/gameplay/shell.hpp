// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/entity_bounds.hpp>

namespace circuit::gameplay::detail::shell {
[[nodiscard]] physics::Aabb bounds(const Entity&);
void advance(RuleContext&, EntityId);
void hurt(RuleContext&, EntityId, bool missile);
} // namespace circuit::gameplay::detail::shell

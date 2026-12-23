// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::bees {
void alarm(RuleContext&, contracts::Vec3, contracts::PlayerKey, bool human, bool disturbed_hive = false);
void sting(RuleContext&, EntityId);
void advance(RuleContext&, Entity&);
[[nodiscard]] std::optional<contracts::Vec3> goal(RuleContext&, Entity&);
[[nodiscard]] bool grow(RuleContext&, contracts::BlockPos);
} // namespace circuit::gameplay::detail::bees

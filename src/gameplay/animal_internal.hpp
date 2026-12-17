// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
[[nodiscard]] contracts::Vec3 mature_position(RuleContext& ctx, contracts::Vec3 feet, contracts::AnimalSpecies species);
} // namespace circuit::gameplay::detail

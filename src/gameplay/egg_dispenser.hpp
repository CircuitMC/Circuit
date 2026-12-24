// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"

namespace circuit::gameplay::detail {
// The dispenser commits its own slot and feedback only on success.
[[nodiscard]] bool dispense_egg(RuleContext&, BlockPos front, Direction facing, const ItemStack&);
} // namespace circuit::gameplay::detail

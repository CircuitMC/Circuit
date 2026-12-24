// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/rules.hpp>

namespace circuit::gameplay::detail {
// Preflight shares the same state and cage validation as the commit.
[[nodiscard]] contracts::Result<bool> placement_cell(RuleContext&, const contracts::SetBlock&, bool preflight);
} // namespace circuit::gameplay::detail

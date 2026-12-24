// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"

namespace circuit::gameplay::detail {
[[nodiscard]] contracts::Result<std::function<void()>> plan_projectile_summon(
    RuleContext&, const contracts::SummonEntity&);
} // namespace circuit::gameplay::detail

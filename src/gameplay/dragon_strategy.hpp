// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
void dragon_strategy(RuleContext&, Entity&);
void retire_breath(RuleContext&, const Entity&);
} // namespace circuit::gameplay::detail

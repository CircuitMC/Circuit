// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::archaeology {
using Plan = contracts::Result<std::function<void()>>;
Plan place(RuleContext&, const contracts::SetBlock&, BlockState, bool*);
Plan stroke(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
} // namespace circuit::gameplay::detail::archaeology

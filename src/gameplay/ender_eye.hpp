// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::eyes {
contracts::Result<std::function<void()>> launch(RuleContext&, const contracts::PlayerUseItem&, const PlayerInventory&);
void turn(RuleContext&, EntityId, Entity&);
} // namespace circuit::gameplay::detail::eyes

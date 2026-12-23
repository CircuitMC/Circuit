// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <functional>

namespace circuit::gameplay::detail::music {

using Plan = contracts::Result<std::function<void()>>;
std::optional<Plan> interact(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
bool accepts(RuleContext&, const ItemStack&);
std::uint8_t signal(RuleContext&, BlockPos);
void create(RuleContext&, BlockPos);
void changed(RuleContext&, BlockPos);
void clear(RuleContext&, BlockPos, bool drop);
void tick(RuleContext&, BlockPos);

} // namespace circuit::gameplay::detail::music

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/vessel_use.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

struct VesselChange {
    BlockState state;
    contracts::VesselUse action;
    ItemStack output;
};

std::optional<VesselChange> bottled_mud(RuleContext&, const ItemStack&, BlockState);
std::optional<VesselChange> vessel_change(RuleContext&, const contracts::PlayerUse&, const ItemStack&, BlockState);
ItemStack exchange_vessel(RuleContext&, PlayerInventory&, const contracts::PlayerUse&, const VesselChange&);

} // namespace circuit::gameplay::detail

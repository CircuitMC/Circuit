// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/container_use.hpp>
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail {

struct Collection {
    contracts::PlayerKey player;
    std::uint8_t slot;
    bool survival;
    contracts::Vec3 eye;
    std::uint64_t admission;
};

using ContainerPlan = contracts::Result<std::function<void()>>;
ContainerPlan plan_collection(RuleContext&, Collection, BlockPos, contracts::ContainerUse, ItemStack);
ContainerPlan plan_shear_hive(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&);
ContainerPlan plan_powder_snow(RuleContext&, const contracts::PlayerUse&, BlockState clicked);
void drop_from_hand(RuleContext&, contracts::Vec3, float yaw, float pitch, std::uint64_t seed, ItemStack);

} // namespace circuit::gameplay::detail

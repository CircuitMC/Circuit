// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "container_use.hpp"

namespace circuit::gameplay::detail {

// Decode the entire bucket before changing the target or consuming a
// random draw. The caller reserves the fish and any overflow item first.
struct FishRelease {
    Entity body;
    std::uint32_t missing{};
};
[[nodiscard]] std::optional<FishRelease> prepare_release(RuleContext&, const ItemStack&, BlockPos);
void release_fish(RuleContext&, FishRelease, contracts::PlayerKey);

ContainerPlan plan_capture(RuleContext&, Collection, const Entity& fish);
ContainerPlan plan_release(RuleContext&, Collection, const ItemStack&, BlockPos);

} // namespace circuit::gameplay::detail

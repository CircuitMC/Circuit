// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/population_traits.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/contracts/commands.hpp>
#include <functional>

namespace circuit::gameplay::detail {
void prepare_resident(RuleContext&, Entity&, bool choose_type, bool choose_job);
using VillagePlan = contracts::Result<std::function<void()>>;
[[nodiscard]] VillagePlan plan_resident(RuleContext&, const contracts::SpawnResident&);
[[nodiscard]] VillagePlan plan_visit(RuleContext&, const contracts::PlayerVisit&);
[[nodiscard]] VillagePlan plan_merchant(RuleContext&, const contracts::PlayerMerchant&);
} // namespace circuit::gameplay::detail

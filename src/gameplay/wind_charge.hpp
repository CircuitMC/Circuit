// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// The caller samples the final launch vector. Item throws add inherited
// movement only after the initial bearing has been calculated.
[[nodiscard]] Entity create_wind_charge(EntityKind, contracts::Vec3 position, contracts::Vec3 velocity,
                                         entity::Uuid owner, const contracts::VersionBundle&);

void wind_pressure(RuleContext&, const Entity&, contracts::Vec3 center);
void enchanted_wind(RuleContext&, contracts::PlayerKey, contracts::Vec3 center, float radius, float strength);

} // namespace circuit::gameplay::detail

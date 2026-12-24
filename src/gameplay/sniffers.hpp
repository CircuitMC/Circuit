// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::sniffers {
void advance(RuleContext&, Entity&);
bool still(const Entity&);
std::optional<contracts::Vec3> approach(const Entity&);
} // namespace circuit::gameplay::detail::sniffers

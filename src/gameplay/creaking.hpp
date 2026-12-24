// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "hostile.hpp"

namespace circuit::gameplay::detail::creaking {
bool bound(const Entity&);
bool still(const Entity&);
bool attend(RuleContext&, Entity&, HostileProfile);
// blow is the third value of creaking_recoil. False if the body takes no hit now.
bool recoil(RuleContext&, EntityId, std::uint64_t blow = 0);
} // namespace circuit::gameplay::detail::creaking

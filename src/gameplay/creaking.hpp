// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "hostile.hpp"

namespace circuit::gameplay::detail::creaking {
bool bound(const Entity&);
bool still(const Entity&);
bool attend(RuleContext&, Entity&, HostileProfile);
bool recoil(RuleContext&, EntityId);
} // namespace circuit::gameplay::detail::creaking

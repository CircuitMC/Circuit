// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>

namespace circuit::gameplay::detail {
// A projectile can hit directly or cause a radial blast. A TNT
// minecart can additionally be set off by a non-player entity.
struct BlastImpact {
    bool radial{};
    contracts::EntityId initiator{};
};
} // namespace circuit::gameplay::detail

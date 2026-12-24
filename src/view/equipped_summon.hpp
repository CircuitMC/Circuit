// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "mob_summon.hpp"

namespace circuit::view {
[[nodiscard]] bool equipped_fields(contracts::SpawnGroundMob&, const server::Wire&, const protocol::nbt::Tag&);
} // namespace circuit::view

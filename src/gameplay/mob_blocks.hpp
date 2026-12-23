// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

static_assert(static_cast<unsigned>(EntityKind::silverfish) == 36 &&
              static_cast<unsigned>(EntityKind::iron_golem) == 37 &&
              static_cast<unsigned>(RemovalReason::despawned) == 1);

// Propagate a player only to the direct placement, never to recursive
// neighbours. Non-player writes still use set_block.
bool place_by_player(RuleContext&, contracts::BlockPos, BlockState, contracts::PlayerKey);
bool assemble_golem(RuleContext&, contracts::BlockPos head, BlockState, contracts::PlayerKey);
bool dispense_head(RuleContext&, contracts::BlockPos, contracts::Direction, bool skull);

// Report a handled infested host. Its caller has already decided whether
// this break is eligible to drop items or is caused by an explosion.
bool release_silverfish(RuleContext&, contracts::BlockPos, BlockState, const contracts::ItemStack&, bool exploded);

// True when the live actor has hidden and its ordinary turn must stop.
bool silverfish_blocks(RuleContext&, EntityId, Entity&);

} // namespace circuit::gameplay::detail

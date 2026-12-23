// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::detail {

void request_glide(RuleContext&, PlayerInventory&, PlayerAvatar&, player::Pose);
void glide_turn(RuleContext&, PlayerInventory&, PlayerAvatar&);

} // namespace circuit::gameplay::detail

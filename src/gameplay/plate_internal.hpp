// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay::detail {
void check_animal_plates(RuleContext&, const Entity&);
void check_player_plates(RuleContext&, const Presence&);
} // namespace circuit::gameplay::detail

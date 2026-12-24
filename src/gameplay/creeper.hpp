// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

void prepare_hostile_mob(RuleContext&, Entity&);

void run_hostile_mob(RuleContext&, EntityId, Entity&);

} // namespace circuit::gameplay::detail

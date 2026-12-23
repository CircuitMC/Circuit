// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
void emit_creeper_cloud(RuleContext&, const Entity&);
void run_area_cloud(RuleContext&, EntityId, Entity&);
} // namespace circuit::gameplay::detail

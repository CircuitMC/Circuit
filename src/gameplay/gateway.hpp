// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::gates {
void tick(RuleContext&, BlockPos);
void visit(RuleContext&, EntityId);
[[nodiscard]] std::optional<BlockPos> landing(RuleContext&, BlockPos);
} // namespace circuit::gameplay::detail::gates

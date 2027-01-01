// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::door_keeping {
bool keeps_doors(EntityKind) noexcept;
// A turn on its way: now and then it opens the doors at the cell it comes from
// and the one it goes to, and closes those it has left behind.
void look(RuleContext&, Entity&);
// As it lies down it closes what it left open.
void rest(RuleContext&, Entity&);
} // namespace circuit::gameplay::detail::door_keeping

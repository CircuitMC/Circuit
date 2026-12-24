// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "end_arena.hpp"
#include <optional>

namespace circuit::gameplay::detail::arena {
struct Fountain {
    BlockPos center;
    bool open{};
};
std::optional<Fountain> find_fountain(RuleContext&);
BlockPos fountain_site(RuleContext&);
void build_fountain(RuleContext&, BlockPos center, bool open, bool egg);
void next_gateway(RuleContext&, EndFight&);
} // namespace circuit::gameplay::detail::arena

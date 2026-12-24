// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::hives {
using Plan = contracts::Result<std::function<void()>>;
Plan place(RuleContext&, const contracts::SetBlock&, BlockState, bool*);
bool enter(RuleContext&, Entity&);
std::optional<contracts::Vec3> home(RuleContext&, const contracts::wildlife::Bee&);
void tick(RuleContext&, contracts::BlockPos, BlockState);
void harvest(RuleContext&, contracts::BlockPos, contracts::PlayerKey);
struct Harvest {
    contracts::ItemStack drop;
    bool free{};
    std::uint8_t bees{}; // still inside when it breaks
};
contracts::Result<Harvest> prepare_break(RuleContext&, const contracts::PlayerBreak&, BlockState, const contracts::ItemStack&);
void broken(RuleContext&, contracts::BlockPos, BlockState, contracts::PlayerKey breaker = {});
} // namespace circuit::gameplay::detail::hives

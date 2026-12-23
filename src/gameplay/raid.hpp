// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <map>

namespace circuit::gameplay::detail::raids {
[[nodiscard]] RaidLevel* level(RuleContext&);
[[nodiscard]] Raid* at(RaidLevel&, BlockPos);
[[nodiscard]] Raid* joined(RuleContext&, const Entity&);
void omens(RuleContext&, RaidState&, RaidLevel*, const Presence&);
void tick(RuleContext&, const std::map<contracts::PlayerKey, Presence>* present = nullptr);
void attempt(RuleContext&, Raid&);
void credit(RuleContext&, const Entity&, contracts::PlayerKey);
void leave(Entity&);
} // namespace circuit::gameplay::detail::raids

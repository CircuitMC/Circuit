// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::animal {
// Resolve one strike and any secondary targets as a single command.
// The result indicates whether to charge the attacking player's tool.
struct Melee {
    float amount, sweep_amount;
    std::uint64_t flags;
};
[[nodiscard]] contracts::Result<bool> strike_animals(RuleContext&, const PlayerInventory&, const Entity& target,
                                                      std::uint64_t admission, Melee);

} // namespace circuit::gameplay::animal

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// Resolve the target and reserve capacity for the entire wool roll before
// changing the animal, tool or sequence. Commit on the same serial root.
struct Shearing {
    EntityId sheep;
    contracts::Vec3 feet;
    std::uint64_t seed;
    RandomSequence next;
    unsigned wool;
};
[[nodiscard]] std::optional<Shearing> plan_shearing(RuleContext&, const Entity&, const ItemStack&);
void shear(RuleContext&, const Shearing&, contracts::PlayerKey actor);
} // namespace circuit::gameplay::detail

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <array>

namespace circuit::gameplay::detail {

// Resolve the target and reserve capacity for all rolled items before
// changing the animal, tool or sequence. Commit on the same serial root.
struct Shearing {
    EntityId target;
    contracts::Vec3 feet;
    std::uint64_t seed;
    RandomSequence next;
    unsigned count;
    std::array<std::uint16_t, 2> mushrooms{};
};
[[nodiscard]] std::optional<Shearing> plan_shearing(RuleContext&, const Entity&, const ItemStack&);
void shear(RuleContext&, const Shearing&, contracts::PlayerKey actor);
} // namespace circuit::gameplay::detail

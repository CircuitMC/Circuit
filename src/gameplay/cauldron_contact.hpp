// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>
#include <optional>

namespace circuit::gameplay::detail {

struct CauldronContact {
    bool in_lava{};
    bool extinguished{};
};

// Check the actual body after movement. An extinguished entity stops
// burning even when it has no permission to lower the cauldron level.
[[nodiscard]] CauldronContact cauldron_contact(RuleContext& ctx, const physics::Aabb& body,
                                                bool burning, bool may_modify, std::optional<Vec3> previous = {});

} // namespace circuit::gameplay::detail

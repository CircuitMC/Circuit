// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>
#include <vector>

namespace circuit::gameplay::animal {

// Shared by natural selection and the ordinary spawner. Initial hut
// occupants are installed by the structure and skip this predicate.
[[nodiscard]] bool cat_ground(RuleContext& ctx, BlockPos feet);

// A ready cage, after selection of a position and before the status
// event. A successful attempt appends the actual body to this pulse.
[[nodiscard]] bool place_caged_mob(RuleContext& ctx, EntityKind kind, Vec3 feet,
                                    std::vector<physics::Aabb>& occupied,
                                    const contracts::cage_plan::Candidate* candidate = nullptr);

} // namespace circuit::gameplay::animal

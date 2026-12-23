// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/physics.hpp>
#include <optional>

namespace circuit::gameplay {
struct Entity;

// The collision box at the current position, including age-dependent sizes.
[[nodiscard]] physics::Aabb entity_bounds(const Entity& entity);

// Offset from the feet for local coordinates and facing an entity.
// An absent height cannot safely be replaced by the bounding box height.
[[nodiscard]] std::optional<float> entity_eye_height(const Entity& entity);

} // namespace circuit::gameplay

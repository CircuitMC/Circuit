// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/physics.hpp>
#include <string>
#include <string_view>

namespace circuit::view {
// The squared distance from a point to a box.
[[nodiscard]] double beyond(const contracts::Vec3& from, const gameplay::physics::Aabb& box);
// The item a middle click on this block asks for, both without a namespace.
// A name that no item has means there is nothing to pick.
[[nodiscard]] std::string picked_item(std::string_view block, bool sticky = false);
} // namespace circuit::view

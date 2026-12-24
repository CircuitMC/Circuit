// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/equipment.hpp>

namespace circuit::gameplay {

// A glider works only in the slot specified by its equipment component.
[[nodiscard]] bool usable_glider(const contracts::ItemStack&, equipment::Slot, int protocol) noexcept;

// The horizontal and vertical inertia of one unobstructed player turn.
// The client's reported displacement remains independent of this velocity.
[[nodiscard]] contracts::Vec3 glide_motion(contracts::Vec3 motion, float yaw, float pitch, bool slow_falling) noexcept;

} // namespace circuit::gameplay

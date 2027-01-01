// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit::gameplay::player {

// The pose of a player and the `scale` attribute, which both decide the box
// and the height of the eyes (survival/scaled). Rules that care about the pose
// alone read it as its number.
struct Stance {
    std::int32_t pose{};
    float scale{1};
    constexpr Stance(std::int32_t id = 0, float size = 1) noexcept : pose(id), scale(size) {}
    constexpr operator std::int32_t() const noexcept { return pose; }
};

// A height of an ordinary player for this one. The size 1 changes no bit.
[[nodiscard]] constexpr double tall(double height, Stance stance) noexcept { return height * stance.scale; }
[[nodiscard]] constexpr float tall(float height, Stance stance) noexcept { return height * stance.scale; }

// The height of the eyes: gliding, swimming and spinning bodies lie flat.
[[nodiscard]] constexpr float eyes(Stance stance) noexcept {
    const auto lying = stance.pose == 1 || stance.pose == 3 || stance.pose == 4;
    return tall(lying ? .4f : stance.pose == 5 ? 1.27f : 1.62f, stance);
}

} // namespace circuit::gameplay::player

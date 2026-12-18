// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cmath>

namespace circuit::gameplay::detail {

// The caller supplies the distances actually counted by the version
// and entity. Players can also change their safe distance.
[[nodiscard]] inline double fall_points(double distance, double safe, bool includes_landing) noexcept {
    const auto excess = distance - safe;
    return includes_landing ? std::floor(excess) : std::ceil(excess);
}

} // namespace circuit::gameplay::detail

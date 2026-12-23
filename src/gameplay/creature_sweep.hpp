// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::gameplay::animal {

inline constexpr double contact_inset = 1e-5;

// Entering a cell with the lower corner of the inset box visits
// the full body at that crossing. The starting cell is not a visit.
// A short leg in one cell still tests the final box.
template<class Visit>
void creature_sweep(const physics::Aabb& end, contracts::Vec3 step, bool separate, Visit visit) {
    const auto leg = [&](const physics::Aabb& start, const physics::Aabb& finish) {
        const auto low = std::min(start.min_y, finish.min_y);
        struct Axis {
            double from, to;
            int cell = static_cast<int>(std::floor(from + contact_inset));
            int last = static_cast<int>(std::floor(to + contact_inset));
            [[nodiscard]] double crossing() const {
                if (cell == last) return 2.;
                const auto boundary = (cell < last ? cell + 1 : cell) - contact_inset;
                return (boundary - from) / (to - from);
            }
        };
        std::array axes{Axis{start.min_x, finish.min_x}, Axis{start.min_y, finish.min_y}, Axis{start.min_z, finish.min_z}};
        for (;;) {
            double first = 1.;
            for (const auto& axis : axes) first = std::min(first, axis.crossing());
            if (first >= 1.) break;
            std::array<double, 3> offsets{};
            for (unsigned i = 0; i < axes.size(); ++i) {
                auto& axis = axes[i];
                const auto distance = axis.to - axis.from;
                offsets[i] = distance * first;
                if (axis.crossing() == first) {
                    axis.cell += distance > 0 ? 1 : -1;
                    // Step inside the entered cell, keeping the nudge
                    // below the inset and never going past the endpoint.
                    offsets[i] = std::copysign(std::min(std::abs(distance), std::abs(offsets[i]) + 1e-7), distance);
                }
            }
            visit(start.move(offsets[0], offsets[1], offsets[2]), low);
        }
        visit(finish, low);
    };
    if (step == contracts::Vec3{}) {
        visit(end, end.min_y);
        return;
    }
    auto from = end.move(-step.x, -step.y, -step.z);
    // 1.21.8 reports separate legs in collision order. In 1.21.4
    // adding a short vertical leg to an exit leaves the result alone.
    if (separate && step.y && (step.x || step.z)) {
        const auto above = end.move(-step.x, 0., -step.z);
        leg(from, above);
        from = above;
    }
    if (separate && step.x && step.z) {
        const auto side = std::abs(step.x) < std::abs(step.z) ? end.move(-step.x, 0., 0.) : end.move(0., 0., -step.z);
        leg(from, side);
        from = side;
    }
    leg(from, end);
}

} // namespace circuit::gameplay::animal

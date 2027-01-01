// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/physics.hpp>
#include <cmath>

namespace circuit::gameplay::physics {
inline constexpr double epsilon = 1.0e-7;

// The cells whose blocks may have a box in `area`: one more on every side,
// for shapes that reach beyond their cell.
template <class F>
void for_each_cell(const Aabb& area, F&& f) {
    const auto first = [](double v) { return static_cast<std::int32_t>(std::floor(v - epsilon)) - 1; };
    const auto last = [](double v) { return static_cast<std::int32_t>(std::floor(v + epsilon)) + 1; };
    for (auto x = first(area.min_x); x <= last(area.max_x); ++x)
        for (auto y = first(area.min_y); y <= last(area.max_y); ++y)
            for (auto z = first(area.min_z); z <= last(area.max_z); ++z) f(contracts::BlockPos{x, y, z});
}

inline Aabb world_box(contracts::BlockPos p, const registry::Box& b) {
    return {p.x + b.min_x, p.y + b.min_y, p.z + b.min_z, p.x + b.max_x, p.y + b.max_y, p.z + b.max_z};
}

// Movement clips against one flat list. Avoid a list per cell, especially
// for the ring of floor blocks that miss the sweep. On a hit keep the
// entire shape in its original order, even the parts outside the sweep.
template <class Shapes>
std::vector<Aabb> movement_boxes(const Aabb& area, Shapes&& shapes, std::optional<contracts::BlockPos> support) {
    std::vector<Aabb> out;
    for_each_cell(area, [&](contracts::BlockPos p) {
        const auto boxes = shapes(p);
        if (boxes.empty() || support == p) return;
        for (const auto& b : boxes) {
            const auto box = world_box(p, b);
            if (!box.intersects(area)) continue;
            if (boxes.size() == 1) out.push_back(box);
            else for (const auto& part : boxes) out.push_back(world_box(p, part));
            break;
        }
    });
    return out;
}
} // namespace circuit::gameplay::physics

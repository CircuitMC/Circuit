// SPDX-License-Identifier: AGPL-3.0-only
#include "cow_group.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::gameplay::animal {
namespace {
using physics::Aabb;

bool valid_box(const Aabb& b) {
    return contracts::finite({b.min_x, b.min_y, b.min_z}) && contracts::finite({b.max_x, b.max_y, b.max_z}) &&
           b.min_x < b.max_x && b.min_y < b.max_y && b.min_z < b.max_z;
}

SiteStatus support(const GroundView& map, const Aabb& box) {
    if (box.min_y == map.world.min_y || box.max_y > map.world.min_y + map.world.height ||
        box.min_x < -contracts::world_border || box.max_x > contracts::world_border ||
        box.min_z < -contracts::world_border || box.max_z > contracts::world_border)
        return SiteStatus::invalid;
    // A body on a seam may overlap a column other than its owner.
    const auto floor = static_cast<int>(box.min_y) - 1;
    for (int x = static_cast<int>(std::floor(box.min_x)); x < box.max_x; ++x)
        for (int z = static_cast<int>(std::floor(box.min_z)); z < box.max_z; ++z) {
            if (!map.available(contracts::chunk_of({x, floor, z}))) return SiteStatus::unavailable;
            for (int y = floor; y < box.max_y; ++y) {
                const auto cell = map.read({x, y, z});
                if (cell == GroundCell::unknown) return SiteStatus::unavailable;
                if (y == floor) {
                    if (cell != GroundCell::solid) return SiteStatus::unsupported;
                } else if (cell != GroundCell::open) return SiteStatus::blocked;
            }
        }
    return SiteStatus::clear;
}
} // namespace

std::vector<SiteStatus> check_ground_group(const GroundView& map, std::span<const SpawnSite> candidates,
                                           std::span<const Aabb> occupied) {
    std::vector<SiteStatus> result(candidates.size(), SiteStatus::invalid);
    if (candidates.empty() || !map.read || !map.available || map.world.height <= 0 ||
        static_cast<std::int64_t>(map.world.min_y) + map.world.height > std::numeric_limits<int>::max() ||
        !std::ranges::all_of(occupied, valid_box)) return result;
    std::vector<Aabb> accepted;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto& [species, age, p] = candidates[i];
        const auto body = dimensions(species, age);
        if (!body || !contracts::within_border(p) || !map.world.contains_position_y(p.y) || p.y != std::floor(p.y)) continue;
        const auto box = physics::box_at(p, body->width, body->height);
        auto& status = result[i];
        status = support(map, box);
        if (status != SiteStatus::clear) continue;
        const auto overlaps = [&](const Aabb& other) { return box.intersects(other); };
        if (std::ranges::any_of(occupied, overlaps) || std::ranges::any_of(accepted, overlaps))
            status = SiteStatus::occupied;
        else
            accepted.push_back(box);
    }
    return result;
}
} // namespace circuit::gameplay::animal

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <span>
#include <vector>

namespace circuit::server::climate {

// Six quantized climate intervals and the offset, treated as a point
// on the last axis. Report endpoints are in [-20000, 20000].
struct Bounds {
    std::array<std::int32_t, 7> lo{}, hi{};

    void enclose(const Bounds& other) {
        for (std::size_t i = 0; i < lo.size(); ++i) {
            lo[i] = std::min(lo[i], other.lo[i]);
            hi[i] = std::max(hi[i], other.hi[i]);
        }
    }
    int centre(std::size_t i) const { return (lo[i] + hi[i]) / 2; }
    int radius() const {
        int sum{};
        for (std::size_t i = 0; i < lo.size(); ++i) sum += std::abs(centre(i));
        return sum;
    }
    int extent() const {
        int sum{};
        for (std::size_t i = 0; i < lo.size(); ++i) sum += hi[i] - lo[i];
        return sum;
    }
};

// At equal distance the first region visited in the packed climate
// table wins, unless the preceding region also minimizes the distance.
// Derive that order once. The query index can then visit either child
// first without changing ties or the externally visible biome palette.
inline std::vector<std::size_t> report_order(std::span<const Bounds> boxes) {
    constexpr std::size_t fanout = 6;
    const auto before = [](const Bounds& a, const Bounds& b, std::size_t axis, bool absolute) {
        for (std::size_t step = 0; step < a.lo.size(); ++step) {
            const auto i = (axis + step) % a.lo.size();
            int x = a.centre(i), y = b.centre(i);
            if (absolute) {
                x = std::abs(x);
                y = std::abs(y);
            }
            if (x != y) return x < y;
        }
        return false;
    };
    std::vector<std::size_t> order(boxes.size()), result;
    std::iota(order.begin(), order.end(), std::size_t{});
    result.reserve(boxes.size());
    const auto visit = [&](auto&& self, std::span<std::size_t> items) -> void {
        if (items.size() <= fanout) {
            std::stable_sort(items.begin(), items.end(), [&](auto a, auto b) {
                return boxes[a].radius() < boxes[b].radius();
            });
            result.insert(result.end(), items.begin(), items.end());
            return;
        }
        // Pack complete subtrees first. Choose the axis whose adjacent
        // groups have the smallest total extent across all seven axes.
        std::size_t width = 1;
        while (width * fanout < items.size()) width *= fanout;
        const auto sort_along = [&](std::size_t axis) {
            std::stable_sort(items.begin(), items.end(), [&](auto a, auto b) {
                return before(boxes[a], boxes[b], axis, false);
            });
        };
        struct Group {
            Bounds box;
            std::span<std::size_t> members;
        };
        const std::size_t count = (items.size() + width - 1) / width;
        std::array<Group, fanout> groups{};
        std::size_t best_axis{};
        int best_extent{};
        for (std::size_t axis = 0; axis < boxes.front().lo.size(); ++axis) {
            sort_along(axis);
            std::array<Group, fanout> candidate{};
            int extent{};
            for (std::size_t g = 0; g < count; ++g) {
                auto members = items.subspan(g * width, std::min(width, items.size() - g * width));
                auto box = boxes[members.front()];
                for (auto i : members.subspan(1)) box.enclose(boxes[i]);
                extent += box.extent();
                candidate[g] = {box, members};
            }
            if (!axis || extent < best_extent) {
                best_axis = axis;
                best_extent = extent;
                groups = candidate;
            }
        }
        sort_along(best_axis);
        std::stable_sort(groups.begin(), groups.begin() + count, [&](const Group& a, const Group& b) {
            return before(a.box, b.box, best_axis, true);
        });
        for (std::size_t i = 0; i < count; ++i) self(self, groups[i].members);
    };
    visit(visit, order);
    return result;
}

} // namespace circuit::server::climate

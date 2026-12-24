// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <functional>
#include <optional>

namespace circuit::gameplay { class RuleContext; }

namespace circuit::gameplay::detail {

[[nodiscard]] BlockState nether_portal(contracts::Direction along);
[[nodiscard]] bool is_nether_portal(BlockState cell);

// The lower corner has the smaller coordinate along the horizontal axis.
struct NetherOpening {
    BlockPos origin;
    contracts::Direction along;
    int width, height;
    bool operator==(const NetherOpening&) const = default;
};

using PortalReader = std::function<BlockState(BlockPos)>;
[[nodiscard]] std::optional<NetherOpening> nether_opening(BlockPos at, const PortalReader& read);

// Search the inclusive square in the other dimension. Each interior
// block is a candidate, even in a saved column. A large opening may
// extend out of the search area and must still be measured in full.
class PortalSearch {
public:
    // `border` as it lies in the destination.
    PortalSearch(contracts::DimensionId destination, contracts::Vec3 position, contracts::BorderEdges border = {});
    [[nodiscard]] BlockPos target() const { return target_; }
    [[nodiscard]] int radius() const { return radius_; }
    void consider(BlockPos cell);
    [[nodiscard]] std::optional<BlockPos> nearest() const { return nearest_; }

private:
    contracts::BorderEdges border_;
    BlockPos target_;
    int radius_;
    std::optional<BlockPos> nearest_;
};

[[nodiscard]] NetherOpening build_nether_gate(RuleContext& ctx, BlockPos target, contracts::Direction along);
// Map the center of the feet through both openings, preserving the
// perpendicular distance even when the center is outside the slab.
[[nodiscard]] Vec3 gate_position(Vec3 feet, double width, double height,
                                 std::optional<NetherOpening> from, NetherOpening to);
void nether_arrival(Entity& item, std::optional<NetherOpening> from, NetherOpening to);
} // namespace circuit::gameplay::detail

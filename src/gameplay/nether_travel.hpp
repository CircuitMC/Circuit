// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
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
// A portal ticket loads three columns around its own, and none of them may
// lie beyond the world border. Arrivals keep that distance from it.
inline constexpr int arrival_edge = contracts::world_border - 3 * 16;
[[nodiscard]] constexpr bool arrival_fits(BlockPos p) noexcept {
    return p.x >= -arrival_edge && p.x < arrival_edge && p.z >= -arrival_edge && p.z < arrival_edge;
}
[[nodiscard]] constexpr BlockPos arrival_site(BlockPos p) noexcept {
    return {std::clamp(p.x, -arrival_edge, arrival_edge - 1), p.y, std::clamp(p.z, -arrival_edge, arrival_edge - 1)};
}

class PortalSearch {
public:
    // `border` as it lies in the destination. The target also stays within
    // `limit` of the origin (HostRules::size).
    PortalSearch(contracts::DimensionId destination, contracts::Vec3 position, std::int32_t limit, contracts::BorderEdges border = {});
    PortalSearch(contracts::DimensionId destination, contracts::Vec3 position, contracts::BorderEdges border = {})
        : PortalSearch(destination, position, contracts::HostRules::max_size, border) {}
    [[nodiscard]] BlockPos target() const { return target_; }
    [[nodiscard]] int radius() const { return radius_; }
    void consider(BlockPos cell);
    [[nodiscard]] std::optional<BlockPos> nearest() const { return nearest_; }
    // The chunks around the target that nobody had loaded when the body left.
    void unread(std::vector<contracts::ChunkPos> chunks) { unread_ = std::move(chunks); }
    [[nodiscard]] const std::vector<contracts::ChunkPos>& unread() const { return unread_; }

private:
    contracts::BorderEdges border_;
    BlockPos target_;
    int radius_;
    std::optional<BlockPos> nearest_;
    std::vector<contracts::ChunkPos> unread_;
};

// Without the Nether a portal is still touched, but takes nobody there.
[[nodiscard]] bool nether_closed(const RuleContext& ctx);

// The first column that the search reads in one of the `unread` chunks has no
// height yet and takes no frame (both official servers, travel/back).
[[nodiscard]] NetherOpening build_nether_gate(RuleContext& ctx, BlockPos target, contracts::Direction along,
                                              std::vector<contracts::ChunkPos> unread = {});
// Map the center of the feet through both openings, preserving the
// perpendicular distance even when the center is outside the slab.
[[nodiscard]] Vec3 gate_position(Vec3 feet, double width, double height,
                                 std::optional<NetherOpening> from, NetherOpening to);
float nether_arrival(Entity& e, std::optional<NetherOpening> from, NetherOpening to);
} // namespace circuit::gameplay::detail

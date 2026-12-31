// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/animal.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace circuit::gameplay { class RuleContext; }

namespace circuit::gameplay::animal {

// Immutable for a query. Neither callback may load or generate a column.
// Only dry, solid full cubes support this walk. Partial shapes, fire and
// fluids are barriers until a navigator supplies their movement rules.
enum class GroundCell { open, solid, barrier, unknown };
struct GroundView {
    contracts::WorldShape world;
    std::function<bool(contracts::ChunkPos)> available;
    std::function<GroundCell(contracts::BlockPos)> read;
    // The moving animal's view also reports rough ground to its caller.
    const RuleContext* context{};
    bool* rough{};
};

struct GroundLimits {
    Dimensions body;
    std::uint8_t climb{};
    std::uint8_t drop{};
    std::uint8_t radius{};
    std::uint16_t budget{};
    // Optional cumulative route limit in level cardinal steps. Zero
    // retains the spatial radius and node budget alone.
    std::uint8_t travel{};
};
enum class PathEnd { reached, blocked, incomplete, exhausted, invalid };
struct GroundPath {
    PathEnd end{PathEnd::invalid};
    // Includes start. If the destination is blocked, the last step is the
    // closest visited foothold. A partial path is never marked reached.
    std::vector<contracts::BlockPos> nodes{};
    std::size_t expanded{};
};

// Revalidate a single cached heading. Finding a route around a new
// obstacle would not make the old edge traversable.
[[nodiscard]] std::optional<contracts::BlockPos> ground_step(
    const GroundView&, GroundLimits, contracts::BlockPos start, int dx, int dz);

// Foot positions are the centers of cells at integral Y. Cardinal edges
// test the swept body above both endpoints, including the top of a drop.
// A diagonal requires both side cells to be walkable at the same level.
[[nodiscard]] GroundPath ground_path(const GroundView&, GroundLimits, contracts::BlockPos start, contracts::BlockPos goal);

} // namespace circuit::gameplay::animal

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "path_cells.hpp"
#include <circuit/gameplay/context.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace circuit::gameplay::detail {

// How a creature gets about: the room it takes, what it can climb and what
// each kind of ground is worth to it.
struct PathBody {
    using Costs = std::array<std::int8_t, static_cast<std::size_t>(PathMatter::unloaded) + 1>;

    std::uint8_t wide{1}, tall{2}; // whole cells
    float step{.6f};               // what it climbs without a jump, in blocks
    std::uint8_t drop{3};          // cells it goes down at once
    std::uint8_t water_drop{3};    // the same onto water
    bool opens_doors{};
    bool floats{};      // keeps to the surface of water
    bool dives{};       // moves up and down in water
    bool flies{};       // needs no floor
    bool treads_lava{}; // walks on lava
    bool treads_powder{}; // plans over powder snow, though it sinks in
    // Costs only count where the way enters the first of a run of costly
    // cells (the drowned of 1.21.8).
    bool careless{};
    double travel{16.}; // longest way, in blocks
    std::uint16_t budget{256}; // cells it looks at from their neighbors
    Costs cost{}, near{};      // in blocks of way; negative: never
    bool operator==(const PathBody&) const = default;

    [[nodiscard]] std::int8_t in(PathMatter m) const noexcept { return cost[static_cast<std::size_t>(m)]; }
    [[nodiscard]] std::int8_t beside(PathMatter m) const noexcept { return near[static_cast<std::size_t>(m)]; }
};

// What a land creature thinks of the ground unless its kind differs.
[[nodiscard]] constexpr PathBody::Costs usual_costs() noexcept {
    PathBody::Costs c{};
    const auto set = [&](PathMatter m, std::int8_t v) { c[static_cast<std::size_t>(m)] = v; };
    for (const auto m : {PathMatter::solid, PathMatter::tall, PathMatter::wooden_door, PathMatter::iron_door, PathMatter::rail,
                         PathMatter::thorns, PathMatter::powder, PathMatter::lava, PathMatter::unloaded}) set(m, -1);
    set(PathMatter::honey, 8);
    set(PathMatter::water, 8);
    set(PathMatter::fire, 16);
    return c;
}
[[nodiscard]] constexpr PathBody::Costs usual_margins() noexcept {
    PathBody::Costs c{};
    for (const auto m : {PathMatter::fire, PathMatter::water, PathMatter::thorns}) c[static_cast<std::size_t>(m)] = 8;
    return c;
}

enum class WayEnd : std::uint8_t { reached, blocked, incomplete, exhausted };
struct Way {
    WayEnd end{WayEnd::blocked};
    // From the start to the goal, or to the place nearest to it. A body wider
    // than a cell stands on the cells from each of these toward +x and +z.
    std::vector<contracts::BlockPos> cells{};
    std::uint32_t expanded{};
};

// The cell of a body with its feet at a point, and the middle of the cells
// it takes from there.
[[nodiscard]] contracts::BlockPos path_anchor(contracts::Vec3 feet, std::uint8_t wide) noexcept;
[[nodiscard]] constexpr double path_middle(std::int32_t cell, std::uint8_t wide) noexcept { return cell + wide * .5; }

// The way to a goal cell. The search only reads loaded blocks and takes
// the same way for the same blocks, including after a restart.
[[nodiscard]] Way find_way(RuleContext&, const PathBody&, contracts::BlockPos start, contracts::BlockPos goal);
// One step of a way, to a neighbor in x and z at whatever height it is.
[[nodiscard]] std::optional<contracts::BlockPos> way_step(RuleContext&, const PathBody&, contracts::BlockPos start, int dx, int dz);
// Whether a body can stand, or swim, in a cell, and the height of the floor there.
[[nodiscard]] std::optional<double> foothold(RuleContext&, const PathBody&, contracts::BlockPos);

// The same over cells that a test describes.
using PathCells = std::function<PathCell(contracts::BlockPos)>;
[[nodiscard]] Way find_way(const PathCells&, const PathBody&, contracts::BlockPos start, contracts::BlockPos goal);

} // namespace circuit::gameplay::detail

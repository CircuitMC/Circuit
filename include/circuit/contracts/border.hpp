// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace circuit::contracts {

// The one world border of a world, shared by its dimensions. Its diameter
// moves with real time, also while ticks are frozen, so the milliseconds that
// passed are an input like any other (WorldBorderChange).
struct WorldBorder {
    static constexpr double widest = 59'999'968;
    static constexpr double farthest = 29'999'984; // of the center and of an edge
    // What a stored border can hold.
    static constexpr double longest = 1e9, strongest = 3.5e38;
    static constexpr std::int64_t slowest = std::int64_t{1} << 52;

    double x{}, z{};
    double from{widest}, to{widest};    // equal at rest
    std::int64_t duration{}, elapsed{}; // milliseconds; both zero at rest
    double damage{0.2};                 // per block beyond the buffer
    double buffer{5};
    std::int32_t warning_blocks{5}, warning_seconds{15};

    [[nodiscard]] bool moving() const noexcept { return duration != 0; }
    [[nodiscard]] std::int64_t left() const noexcept { return duration - elapsed; }
    [[nodiscard]] double size() const noexcept {
        return moving() ? from + (to - from) * (static_cast<double>(elapsed) / static_cast<double>(duration)) : to;
    }
    void advance(std::int64_t milliseconds) noexcept {
        if (!moving() || milliseconds <= 0) return;
        if (milliseconds >= left()) rest(to);
        else elapsed += milliseconds;
    }
    void rest(double diameter) noexcept {
        from = to = diameter;
        duration = elapsed = 0;
    }
    // From the present diameter.
    void move(double diameter, std::int64_t milliseconds) noexcept {
        const auto now = size();
        rest(diameter);
        if (milliseconds <= 0 || now == diameter) return;
        from = now;
        duration = milliseconds;
    }
    // The official servers load any saved value but a negative diameter,
    // which stops them. Two int lengths fit a movement of any command.
    [[nodiscard]] bool valid() const noexcept {
        const auto length = [](double v) { return std::isfinite(v) && v >= 0 && v <= longest; };
        const auto number = [](double v) { return std::isfinite(v) && std::abs(v) <= strongest; };
        return std::abs(x) <= farthest && std::abs(z) <= farthest && length(from) && length(to) && duration >= 0 &&
               duration <= slowest && elapsed >= 0 && (duration ? elapsed < duration : !elapsed && from == to) &&
               number(damage) && number(buffer);
    }
    bool operator==(const WorldBorder&) const = default;
};

// The border as one dimension's blocks and entities meet it. The Nether
// divides the center by eight and keeps the diameter.
struct BorderEdges {
    // Without a border the coordinate limit alone holds (older rule sets).
    double min_x{-world_border}, min_z{-world_border};
    double max_x{world_border}, max_z{world_border};

    // Positive inside. Beyond a corner only the farther axis counts.
    [[nodiscard]] double distance(double x, double z) const noexcept {
        return std::min({x - min_x, max_x - x, z - min_z, max_z - z});
    }
    // By the corner of the block: with an edge at 10.5 block 10 is inside,
    // with one at -10.5 block -11 is not.
    [[nodiscard]] bool contains(BlockPos pos) const noexcept { return contains(pos.x, pos.z); }
    [[nodiscard]] bool contains(double x, double z) const noexcept {
        return x >= min_x && x < max_x && z >= min_z && z < max_z;
    }
    // The point itself, or the nearest one inside. Observed on both official
    // servers: 9.99999 beside an edge at 10.
    [[nodiscard]] Vec3 clamp(Vec3 p) const noexcept {
        constexpr double margin = 1.0e-5f;
        return {std::max(min_x, std::min(p.x, max_x - margin)), p.y, std::max(min_z, std::min(p.z, max_z - margin))};
    }
    bool operator==(const BorderEdges&) const = default;
};

[[nodiscard]] inline BorderEdges edges(const WorldBorder& border, DimensionId dimension) noexcept {
    const double scale = dimension == DimensionId::the_nether ? 8 : 1;
    const auto half = border.size() / 2;
    const auto edge = [](double v) { return std::clamp(v, -WorldBorder::farthest, WorldBorder::farthest); };
    return {edge(border.x / scale - half), edge(border.z / scale - half),
            edge(border.x / scale + half), edge(border.z / scale + half)};
}

// First the time that passed, then a new state from a command.
struct WorldBorderChange {
    std::int64_t milliseconds{};
    std::optional<WorldBorder> state{};
    [[nodiscard]] bool valid() const noexcept {
        return milliseconds >= 0 && milliseconds <= std::int64_t{1} << 52 && (milliseconds || state) && (!state || state->valid());
    }
    void apply(WorldBorder& border) const noexcept {
        border.advance(milliseconds);
        if (state) border = *state;
    }
    bool operator==(const WorldBorderChange&) const = default;
};
} // namespace circuit::contracts

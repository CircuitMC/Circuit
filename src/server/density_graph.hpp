// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "island_density.hpp"
#include "terrain_noise.hpp"
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <memory>
#include <vector>

namespace circuit::server::density {

enum class Op {
    value, gradient, blended, islands, noise, rarity_one, rarity_two, shifted, offset, offset_a, offset_b, grid, flat, clamp, choice, spline,
    add, multiply, minimum, maximum, abs, square, cube, half, quarter, squeeze
};

// One operation of a resolved expression. Its operands precede it.
struct Step {
    Op op{};
    int a{-1}, b{-1}, c{-1}, resource{-1};
    double low{}, high{}, from{}, to{}, bound{};
    bool constant_y{true};
    // Every value lies in this interval, except an island gap (NaN).
    double least{}, most{};
    bool gap{};
    // Noise evaluations below this step: what an unused operand saves.
    int effort{};
};

// Ordinates are steps: a control point may itself be a curve of
// another field. Keeping them in the graph also bounds evaluation work.
struct Curve {
    struct Point {
        float location, slope;
        int ordinate;
    };
    std::vector<Point> points;

    // The last point at or before x, or -1. At either end the curve
    // continues as a line and has no second ordinate.
    [[nodiscard]] int segment(float x) const {
        return static_cast<int>(std::ranges::upper_bound(points, x, {}, &Point::location) - points.begin()) - 1;
    }
    [[nodiscard]] static float extend(const Point& p, float value, float x) {
        return p.slope == 0.f ? value : value + (x - p.location) * p.slope;
    }
    [[nodiscard]] static float between(const Point& left, const Point& right, float a, float b, float x) {
        const float width = right.location - left.location;
        const float t = (x - left.location) / width;
        // Cubic Hermite interpolation as a line plus a correction
        // vanishing at both endpoints. Slopes are per coordinate unit.
        const float chord = b - a;
        const float rise = left.slope * width - chord;
        const float fall = chord - right.slope * width;
        return (a + t * chord) + t * (1.f - t) * (rise + t * (fall - rise));
    }
};

// Immutable after compilation and shared by all evaluations.
struct Graph {
    Graph(contracts::WorldShape s, int w, int h) : shape(s), width(w), height(h) {}
    contracts::WorldShape shape;
    int width, height; // of a noise cell
    std::vector<Step> steps;
    std::vector<TerrainNoise> noises;
    std::unique_ptr<BlendedNoise> terrain;
    std::unique_ptr<IslandDensity> islands;
    std::vector<BlendedNoise::Parameters> blends;
    std::vector<Curve> curves;
    // The interpolated fields that blocks read, by the resource of their step.
    std::vector<int> grids;
    int root{};
};

} // namespace circuit::server::density

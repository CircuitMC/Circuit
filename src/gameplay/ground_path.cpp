// SPDX-License-Identifier: AGPL-3.0-only
#include "ground_path.hpp"
#include "recent_paths.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <tuple>

namespace circuit::gameplay::animal {
namespace {
using contracts::BlockPos;

struct Survey {
    const GroundView& map;
    int half, height;
    bool missing{};

    bool layer(BlockPos feet, int y, GroundCell expected) {
        if (!map.world.contains_y(y)) return false;
        for (int x = feet.x - half; x <= feet.x + half; ++x) {
            for (int z = feet.z - half; z <= feet.z + half; ++z) {
                const BlockPos pos{x, y, z};
                if (!contracts::within_border(pos)) return false;
                const auto cell = map.available(contracts::chunk_of(pos)) ? map.read(pos) : GroundCell::unknown;
                if (cell == GroundCell::unknown) missing = true;
                if (cell != expected) return false;
            }
        }
        return true;
    }

    bool clear(BlockPos feet, int top) {
        for (int y = feet.y; y < top; ++y)
            if (!layer(feet, y, GroundCell::open)) return false;
        return true;
    }

    bool stand(BlockPos p) {
        return layer(p, p.y - 1, GroundCell::solid) && clear(p, p.y + height);
    }

    std::optional<BlockPos> adjacent(BlockPos from, BlockPos to, GroundLimits rules) {
        // Reject a ledge over the origin and a low ceiling over a descent.
        if (stand(to)) return to;
        if (rules.climb) {
            ++to.y;
            if (stand(to) && layer(from, from.y + height, GroundCell::open)) return to;
            --to.y;
        }
        if (!rules.drop || !clear(to, to.y + height)) return {};
        for (int i = 1; i <= rules.drop; ++i) {
            --to.y;
            if (!layer(to, to.y, GroundCell::open)) return {};
            if (layer(to, to.y - 1, GroundCell::solid)) return to;
        }
        return {};
    }

    std::optional<BlockPos> edge(BlockPos from, int dx, int dz, GroundLimits rules) {
        const bool diagonal = dx && dz;
        const BlockPos next{from.x + dx, from.y, from.z + dz};
        if (diagonal && (!stand({next.x, from.y, from.z}) || !stand({from.x, from.y, next.z}))) return {};
        const auto step = adjacent(from, next, rules);
        if (!step || (diagonal && step->y != from.y)) return {};
        return step;
    }
};

struct Trail {
    BlockPos parent;
    int cost;
};

std::optional<Survey> survey(const GroundView& map, GroundLimits rules, BlockPos start, BlockPos goal) {
    const auto [width, height] = rules.body;
    const auto top = static_cast<std::int64_t>(map.world.min_y) + map.world.height;
    if (!map.read || !map.available || map.world.height <= 0 ||
        map.world.min_y < std::numeric_limits<int>::min() + 16 || top > std::numeric_limits<int>::max() - 16 ||
        !contracts::within_border(start) || !contracts::within_border(goal) ||
        !map.world.contains_y(start.y) || !map.world.contains_y(goal.y) ||
        !(width > 0 && width <= 3 && height > 0 && height <= 4) ||
        rules.climb > 1 || rules.drop > 3 || !rules.budget || !rules.radius) return {};
    return Survey{map, width > 1 ? 1 : 0, static_cast<int>(std::ceil(height))};
}
} // namespace

std::optional<BlockPos> ground_step(const GroundView& map, GroundLimits rules, BlockPos start, int dx, int dz) {
    if (dx < -1 || dx > 1 || dz < -1 || dz > 1 || (!dx && !dz)) return {};
    auto terrain = survey(map, rules, start, start);
    if (!terrain || !terrain->stand(start)) return {};
    const auto step = terrain->edge(start, dx, dz, rules);
    if (!step) return {};
    const auto cost = (dx && dz ? 14 : 10) + 10 * std::abs(step->y - start.y);
    if (rules.travel && cost > 10 * rules.travel) return {};
    return step;
}

static GroundPath search(const GroundView& map, GroundLimits rules, BlockPos start, BlockPos goal) {
    auto proposal = survey(map, rules, start, goal);
    if (!proposal) return {};
    auto& terrain = *proposal;
    if (!terrain.stand(start)) return {terrain.missing ? PathEnd::incomplete : PathEnd::blocked};

    // Bounded octile movement with a vertical penalty. Stable tie breaks
    // use coordinates and do not depend on block or column insertion order.
    using Score = std::int64_t;
    using Key = std::tuple<Score, Score, BlockPos>;
    const auto remaining = [goal](BlockPos p) {
        const auto x = std::abs(Score(p.x) - goal.x), z = std::abs(Score(p.z) - goal.z);
        return 10 * (std::max(x, z) + std::abs(Score(p.y) - goal.y)) + 4 * std::min(x, z);
    };
    const int max_cost = rules.travel ? 10 * rules.travel : std::numeric_limits<int>::max();
    std::priority_queue<Key, std::vector<Key>, std::greater<>> frontier;
    std::map<BlockPos, Trail> paths;
    frontier.emplace(remaining(start), remaining(start), start);
    paths.emplace(start, Trail{start, 0});
    auto closest = start;
    GroundPath result{PathEnd::blocked};
    while (!frontier.empty()) {
        auto [estimate, distance, p] = frontier.top();
        frontier.pop();
        const int cost = paths.at(p).cost;
        if (cost + distance != estimate) continue;
        if (result.expanded == rules.budget) {
            result.end = PathEnd::exhausted;
            break;
        }
        ++result.expanded;
        if (distance < remaining(closest)) closest = p;
        if (p == goal) {
            result.end = PathEnd::reached;
            break;
        }
        constexpr std::array<std::pair<int, int>, 8> offsets{{
            {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, 1}, {1, 1}, {-1, -1}, {1, -1}
        }};
        for (const auto& [dx, dz] : offsets) {
            const BlockPos next{p.x + dx, p.y, p.z + dz};
            if (std::max(std::abs(next.x - start.x), std::abs(next.z - start.z)) > rules.radius) continue;
            const bool diagonal = dx && dz;
            const auto across = cost + (diagonal ? 14 : 10);
            if (across > max_cost) continue;
            const auto step = terrain.edge(p, dx, dz, rules);
            if (!step) continue;
            const auto next_cost = across + 10 * std::abs(step->y - p.y);
            if (next_cost > max_cost) continue;
            auto [it, inserted] = paths.try_emplace(*step, Trail{p, next_cost});
            if (!inserted) {
                if (it->second.cost <= next_cost) continue;
                it->second = {p, next_cost};
            }
            const auto left = remaining(*step);
            frontier.emplace(next_cost + left, left, *step);
        }
    }
    if (result.end == PathEnd::blocked && terrain.missing) result.end = PathEnd::incomplete;
    for (auto p = closest;; p = paths.at(p).parent) {
        result.nodes.push_back(p);
        if (p == start) break;
    }
    std::ranges::reverse(result.nodes);
    return result;
}

GroundPath ground_path(const GroundView& map, GroundLimits rules, BlockPos start, BlockPos goal) {
    if (!map.context || !map.read || !map.available) return search(map, rules, start, goal);
    const auto profile = std::tuple{rules.body.width, rules.body.height, rules.climb, rules.drop,
                                    rules.radius, rules.budget, rules.travel};
    thread_local detail::RecentPaths<decltype(profile), GroundCell, GroundPath> recent;
    const auto read = [&](BlockPos p) {
        return map.available(contracts::chunk_of(p)) ? map.read(p) : GroundCell::unknown;
    };
    return recent.find(*map.context, profile, start, goal, read, [&](auto observe) {
        return search({map.world, [](contracts::ChunkPos) { return true; }, observe}, rules, start, goal);
    }, map.rough);
}
} // namespace circuit::gameplay::animal

// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "internal.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/scoreboard.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace circuit::gameplay::operation {
using namespace contracts;
namespace {
struct Spot {
    double x{}, z{};
};

struct Square {
    double x{}, z{}, radius{};
    [[nodiscard]] Spot draw(LevelRandom& random) const {
        const auto a = random.next_double(), b = random.next_double();
        return {x + (2 * a - 1) * radius, z + (2 * b - 1) * radius};
    }
    [[nodiscard]] Spot clamp(Spot s) const {
        return {std::clamp(s.x, x - radius, x + radius), std::clamp(s.z, z - radius, z + radius)};
    }
};

double nearest(const std::vector<Spot>& spots, std::size_t i) {
    auto best = std::numeric_limits<double>::infinity();
    for (std::size_t j = 0; j < spots.size(); ++j)
        if (i != j) best = std::min(best, std::hypot(spots[i].x - spots[j].x, spots[i].z - spots[j].z));
    return best;
}

// Every point closer than `distance` to another moves away from it by half
// of what is missing. Returns whether any did.
bool push_apart(std::vector<Spot>& spots, double distance, const Square& area, LevelRandom& random) {
    bool moved{};
    for (std::size_t i = 0; i < spots.size(); ++i) {
        double dx{}, dz{};
        bool close{};
        for (std::size_t j = 0; j < spots.size(); ++j) {
            if (i == j) continue;
            auto ax = spots[i].x - spots[j].x, az = spots[i].z - spots[j].z;
            auto d = std::hypot(ax, az);
            if (d >= distance) continue;
            close = true;
            if (d < 1e-6) {
                const auto angle = random.next_double() * 6.283185307179586;
                ax = std::cos(angle), az = std::sin(angle), d = 1;
            }
            const auto step = (distance - std::min(d, distance)) / 2 + 1e-3;
            dx += ax / d * step;
            dz += az / d * step;
        }
        if (!close) continue;
        moved = true;
        spots[i] = area.clamp({spots[i].x + dx, spots[i].z + dz});
    }
    return moved;
}

enum class Ground : std::uint8_t { safe, unsafe, unloaded };

// The highest floor at or below `ceiling` with two empty blocks above it.
Ground landing(RuleContext& ctx, const Spot& spot, std::int32_t ceiling, std::int32_t& y) {
    const auto x = static_cast<std::int32_t>(std::floor(spot.x)), z = static_cast<std::int32_t>(std::floor(spot.z));
    if (!within_border(BlockPos{x, 0, z}) || !ctx.chunk_generation(chunk_of(BlockPos{x, 0, z}))) return Ground::unloaded;
    const auto& shape = ctx.world();
    const auto at = [&](std::int32_t h) {
        return shape.contains_y(h) ? ctx.block({x, h, z}) : blocks::air();
    };
    const auto top = std::min(ceiling, shape.min_y + shape.height);
    int room = at(top + 1).is_air();
    for (auto h = top; h >= shape.min_y; --h) {
        const auto s = at(h);
        if (s.is_air()) {
            ++room;
            continue;
        }
        if (room >= 2) {
            y = h + 1;
            const bool bad = s.is(BlockType::water) || is_lava(s) || detail::is_bubble_column(s) || detail::is_fire(s) ||
                             detail::is_soul_fire(s);
            return bad ? Ground::unsafe : Ground::safe;
        }
        room = 0;
    }
    return Ground::unsafe;
}
} // namespace

Planned spread_players(RuleContext& ctx, const SpreadPlayers& op, Scoreboard& scores) {
    const auto level = ctx.dimension();
    const auto& shape = ctx.world();
    if (op.below && *op.below < shape.min_y)
        return refused(OperationFault::spread_height, {double(*op.below), double(shape.min_y)});
    const auto ceiling = op.below.value_or(shape.min_y + shape.height);
    // One group per target, or one per team; everyone without a team shares one.
    std::vector<std::size_t> group;
    std::map<const Scoreboard::Team*, std::size_t> teams;
    std::size_t groups{};
    for (const auto& target : op.targets) {
        const CommandActorLevel scope(ctx, target.level);
        const auto* body = find_body(ctx, target);
        const auto* user = body ? nullptr : find_user(ctx, target);
        if (!body && !user) return refused(OperationFault::missing);
        if (body && target.level != level) return std::unexpected(PlacementStatus::unavailable);
        if (!op.teams) group.push_back(groups++);
        else {
            // Official servers ask only players for their team.
            const auto [it, fresh] = teams.try_emplace(user ? scores.team_for(user->profile.command_name) : nullptr, groups);
            groups += fresh;
            group.push_back(it->second);
        }
    }
    const Square area{op.x, op.z, op.range};
    auto random = std::make_shared<LevelRandom>(ctx.preview_level_random());
    std::vector<Spot> spots(groups);
    for (auto& spot : spots) spot = area.draw(*random);
    std::vector<std::int32_t> heights(groups);
    // The work grows with the square of the group count, so many groups get
    // fewer rounds.
    const auto rounds = std::clamp<std::size_t>((std::size_t{1} << 26) / (groups * groups), 16, 10000);
    bool settled{};
    for (std::size_t round = 0; round < rounds && !settled; ++round) {
        settled = !push_apart(spots, op.distance, area, *random);
        if (!settled) continue;
        for (std::size_t i = 0; i < groups; ++i) {
            const auto ground = landing(ctx, spots[i], ceiling, heights[i]);
            if (ground == Ground::unloaded) return refused(OperationFault::unloaded);
            if (ground == Ground::safe) continue;
            spots[i] = area.draw(*random);
            settled = false;
        }
    }
    double least = std::numeric_limits<double>::infinity(), sum{};
    for (std::size_t i = 0; i < groups; ++i) {
        const auto d = nearest(spots, i);
        least = std::min(least, d);
        sum += d;
    }
    const auto count = static_cast<double>(groups);
    if (!settled) {
        auto plan = refused(OperationFault::spread_failed, {count, op.x, op.z, groups > 1 ? least : 0.});
        plan.work = op.targets.size();
        return plan;
    }
    // A lone target has no neighbor. The official text differs by form.
    const auto mean = groups > 1 ? sum / count : op.teams ? std::numeric_limits<double>::infinity() : 0.;
    for (std::size_t i = 0; i < op.targets.size(); ++i) {
        const auto* body = op.targets[i].id.value ? ctx.peek_entity(op.targets[i].id) : nullptr;
        if (!body || !body->hanging()) continue;
        // The middle of a wide painting can lie in the next column.
        const auto& spot = spots[group[i]];
        const auto at = rest_point(*body, {std::floor(spot.x) + .5, double(heights[group[i]]), std::floor(spot.z) + .5});
        if (!ctx.chunk_generation(chunk_of(block_of(at)))) return refused(OperationFault::unloaded);
    }
    Plan plan{true, static_cast<std::int32_t>(groups), {0, {count, op.x, op.z, mean}}, op.targets.size()};
    plan.apply = [&ctx, level, random, targets = op.targets, group, spots, heights] {
        ctx.random_draws([&](LevelRandom& stream) { return stream = *random, 0; });
        for (std::size_t i = 0; i < targets.size(); ++i) {
            const auto& target = targets[i];
            const auto& spot = spots[group[i]];
            const Vec3 to{std::floor(spot.x) + .5, double(heights[group[i]]), std::floor(spot.z) + .5};
            if (target.id.value) {
                relocate(ctx, target.id, to);
                continue;
            }
            const PlayerKey key{target.high, target.low};
            const auto& avatar = *ctx.peek_player(key)->avatar;
            PlayerTransport move;
            move.player = key;
            move.position = to;
            move.yaw = avatar.yaw;
            move.pitch = avatar.pitch;
            // Who is dead, watches the credits or has a container open in
            // another level stays where they are.
            (void)ctx.transport_player(move, level);
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation

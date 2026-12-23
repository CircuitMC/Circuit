// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_swim.hpp"
#include "internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

namespace circuit::gameplay::detail {
namespace {

double distance2(Vec3 a, Vec3 b) noexcept {
    const auto x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

Vec3 center(BlockPos p) noexcept { return {p.x + .5, double(p.y), p.z + .5}; }

bool open_water(RuleContext& ctx, BlockPos p) {
    if (!contracts::within_border(p) || !ctx.world().contains_y(p.y)) return false;
    const auto state = ctx.block(p);
    return holds_water_fluid(state) &&
           physics::collision_boxes(state, ctx.bundle().schema.content_release).empty();
}

// Skip a nearby node only when the intermediate cells are open water.
// Movement still checks the full species box, including wide salmon.
bool clear_water(RuleContext& ctx, BlockPos origin, BlockPos goal) {
    const int x = goal.x - origin.x, y = goal.y - origin.y, z = goal.z - origin.z;
    const int steps = 2 * std::max({std::abs(x), std::abs(y), std::abs(z)});
    for (int step = 1; step <= steps; ++step) {
        const auto offset = [step, steps](int i) { return static_cast<int>(std::round(double(i) * step / steps)); };
        if (!open_water(ctx, {origin.x + offset(x), origin.y + offset(y), origin.z + offset(z)})) return false;
    }
    return true;
}

std::optional<BlockPos> next_water(RuleContext& ctx, BlockPos origin, BlockPos goal) {
    if (origin == goal || distance2(center(origin), center(goal)) > 24. * 24.) return {};
    if (!open_water(ctx, goal)) return {};
    if (clear_water(ctx, origin, goal)) return goal;

    // Bounded detours around walls and dry gaps. The search horizon is
    // local to Circuit and never asks an inactive column to load.
    struct Node { BlockPos pos, first; };
    std::array<Node, 96> queue;
    queue[0] = {origin, origin};
    std::size_t count{1};
    const auto initial = distance2(center(origin), center(goal));
    auto best = initial;
    std::optional<BlockPos> move;
    constexpr std::array<BlockPos, 6> offsets{{{1, 0, 0}, {-1, 0, 0}, {0, 0, 1},
                                                {0, 0, -1}, {0, 1, 0}, {0, -1, 0}}};
    for (std::size_t i = 0; i < count; ++i) {
        const auto& [p, first] = queue[i];
        for (const auto d : offsets) {
            const BlockPos n{p.x + d.x, p.y + d.y, p.z + d.z};
            if (std::find_if(queue.begin(), queue.begin() + count, [n](const Node& v) { return v.pos == n; }) !=
                queue.begin() + count || !open_water(ctx, n)) continue;
            const auto via = i ? first : n;
            if (n == goal) return via;
            const auto score = distance2(center(n), center(goal));
            if (score < best) {
                best = score;
                move = via;
                if (clear_water(ctx, n, goal)) return via;
            }
            queue[count++] = {n, via};
            if (count == queue.size()) return move;
        }
    }
    return move;
}

struct Threat {
    Vec3 position{};
    double squared{std::numeric_limits<double>::infinity()};
};

Threat nearest_threat(RuleContext& ctx, Vec3 feet) {
    const auto near = ctx.nearest_player(feet, 9.);
    if (!near || distance2(near->position, feet) > 64.) return {};
    Threat result;
    const auto consider = [&](const Presence& p) {
        if (p.spectator) return;
        const auto d = distance2(p.position, feet);
        if (d > 64. || d >= result.squared) return;
        const auto* player = ctx.peek_player(p.player);
        if (!player || !player->avatar || !survival_like(player->avatar->game_mode) || player->avatar->living.dead) return;
        result = {p.position, d};
    };
    consider(*near);
    if (result.squared > 64.) for (const auto& p : ctx.presences()) consider(p);
    return result;
}

void stop_path(FishActivity& path) {
    const auto leader = path.leader;
    const auto wait = path.school_delay;
    path = {};
    path.leader = leader;
    path.school_delay = wait;
}

// Choose at most one nearby leader. A smaller insertion id is a stable
// tie breaker and prevents cycles between simultaneous recruits.
void school(RuleContext& ctx, Entity& e, LevelRandom& random) {
    auto& path = e.fish().activity;
    if (e.kind == EntityKind::pufferfish) return;
    const auto eligible = [&e](const Entity* member) {
        return member && member->kind == e.kind && !member->returns && member->fish().health &&
               !member->fish().no_ai && !member->fish().activity.leader.value;
    };
    if (path.leader.value) {
        const auto* leader = ctx.peek_entity(path.leader);
        if (eligible(leader) && distance2(leader->position, e.position) <= 121.) return;
        path.leader = {};
        if (path.goal == FishGoal::follow) stop_path(path);
        path.school_delay = 40;
        return;
    }
    if (path.school_delay && --path.school_delay) return;
    // A school can assemble after free swimmers have spread. The
    // staggered search and capacity are bounded approximations.
    path.school_delay = static_cast<std::uint8_t>(180 + random.next_int(61));
    if (e.tick_count == 1) return;
    const auto p = contracts::block_of(e.position);
    const auto nearby = ctx.entities_in_cells({p.x - 20, p.y - 20, p.z - 20}, {p.x + 20, p.y + 20, p.z + 20});
    const Entity* leader{};
    for (const auto id : nearby) {
        const auto* member = ctx.peek_entity(id);
        if (!member || member->kind != e.kind || member->returns || !member->fish().health) continue;
        if (member->fish().activity.leader == e.id) return;
        if (!leader && id < e.id && eligible(member) && distance2(member->position, e.position) <= 64.)
            leader = member;
    }
    if (!leader) return;
    const int capacity = e.kind == EntityKind::salmon ? 5 : 9;
    int size = 1;
    for (const auto id : nearby) {
        const auto* member = ctx.peek_entity(id);
        if (member && member->kind == e.kind && member->fish().health &&
            member->fish().activity.leader == leader->id && ++size == capacity) return;
    }
    path.leader = leader->id;
    path.school_delay = 0;
    if (path.goal == FishGoal::wander) stop_path(path);
}

bool select_water(RuleContext& ctx, Entity& e, LevelRandom& random, FishGoal goal, Threat threat) {
    const auto origin = contracts::block_of(e.position);
    const bool evade = goal == FishGoal::flee;
    auto& path = e.fish().activity;
    std::optional<BlockPos> best;
    double score = evade ? threat.squared : 0.;
    for (int i = 0; i < 12; ++i) {
        const BlockPos p{origin.x + random.next_int(17) - 8, origin.y + random.next_int(7) - 3,
                         origin.z + random.next_int(17) - 8};
        if (p == origin || !open_water(ctx, p)) continue;
        const auto d = distance2(center(p), evade ? threat.position : e.position);
        if (d > score) {
            best = p;
            score = d;
            if (!evade) break;
        }
    }
    if (!best) return false;
    if (path.goal == FishGoal::idle) path.speed = 0;
    path.goal = goal;
    path.target = *best;
    path.path_ticks = 80;
    path.repath_ticks = 0;
    return true;
}

void choose(RuleContext& ctx, Entity& e, LevelRandom& random, Threat threat) {
    auto& f = e.fish();
    auto& path = f.activity;
    school(ctx, e, random);
    if (path.path_ticks && (!--path.path_ticks || distance2(e.position, center(path.target)) < .36))
        stop_path(path);
    if (path.goal == FishGoal::panic) return;
    if ((f.hurt_time || f.fire > 0) && select_water(ctx, e, random, FishGoal::panic, {})) return;
    if (path.goal == FishGoal::flee) return;
    if (threat.squared <= 64. && select_water(ctx, e, random, FishGoal::flee, threat)) return;
    if (path.leader.value) {
        const auto* leader = ctx.peek_entity(path.leader);
        if (distance2(e.position, leader->position) < 4.) {
            stop_path(path);
        } else if (path.goal != FishGoal::follow || !path.repath_ticks) {
            path.goal = FishGoal::follow;
            path.target = contracts::block_of(leader->position);
            path.path_ticks = 20;
            path.repath_ticks = 0;
        }
        return;
    }
    if (path.goal == FishGoal::idle && !random.next_int(20))
        select_water(ctx, e, random, FishGoal::wander, {});
}
} // namespace

void navigate_water(RuleContext& ctx, Entity& e, Vec3& velocity) {
    auto& path = e.fish().activity;
    const auto threat = nearest_threat(ctx, e.position);
    auto random = own_random(e);
    choose(ctx, e, random, threat);
    keep_random(e, random);
    if (path.goal == FishGoal::idle) return;
    if (!path.repath_ticks || distance2(e.position, center(path.waypoint)) < .36 || !open_water(ctx, path.waypoint)) {
        const auto step = next_water(ctx, contracts::block_of(e.position), path.target);
        if (!step) {
            stop_path(path);
            return;
        }
        path.waypoint = *step;
        path.repath_ticks = 10;
    }
    --path.repath_ticks;
    // Four cardinal bearings on each release give the nearer multiplier
    // below seven blocks, the faster one from seven through eight.
    const double speed = path.goal == FishGoal::flee ? (threat.squared < 49. ? 1.4 : 1.6)
                       : path.goal == FishGoal::panic ? 1.25 : 1.;
    steer_swimmer(e, velocity, ctx.bundle().protocol, speed);
}
} // namespace circuit::gameplay::detail

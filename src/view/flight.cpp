// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "avatar.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace circuit::view {
namespace {
using namespace contracts;
using namespace gameplay;
constexpr double epsilon = 1.e-7;

// The destination must be clear of blocks, including non-colliding cells.
// A missing column does not establish clearance.
bool clear(const VersionBundle& bundle, const runtime::Engine& engine, DimensionId level, Vec3 feet, std::int32_t pose) {
    const auto height = pose == 1 || pose == 3 ? 0.6 : pose == 5 ? 1.5 : 1.8;
    const auto body = physics::box_at(feet, 0.6, height).inflate(0.0625, 0.0625, 0.0625)
                          .expand_towards(0, -0.55, 0);
    const auto first = block_of({body.min_x, body.min_y, body.min_z});
    const auto last = block_of({body.max_x, body.max_y, body.max_z});
    if (!within_border(first) || !within_border(last)) return false;
    for (auto x = first.x; x <= last.x; ++x)
        for (auto z = first.z; z <= last.z; ++z)
            for (auto y = first.y; y <= last.y; ++y) {
                if (!bundle.shape(level).contains_y(y)) continue;
                const auto state = engine.block(level, {x, y, z});
                if (!state || !state->is_air()) return false;
            }
    return true;
}

// A departure uses collision surfaces under the feet, not the movement
// packet's ground bit. Check the extra cell below for tall shapes.
std::optional<double> floor_gap(const VersionBundle& bundle, const runtime::Engine& engine, DimensionId level, Vec3 feet) {
    const auto body = physics::box_at(feet, 0.6, 0);
    const auto first = block_of({body.min_x, feet.y, body.min_z});
    const auto last = block_of({body.max_x, feet.y, body.max_z});
    if (!within_border(first) || !within_border(last)) return {};
    auto gap = std::numeric_limits<double>::infinity();
    for (auto x = first.x; x <= last.x; ++x)
        for (auto z = first.z; z <= last.z; ++z)
            for (auto y = first.y; y >= first.y - 2; --y) {
                if (!bundle.shape(level).contains_y(y)) continue;
                const auto state = engine.block(level, {x, y, z});
                if (!state || state->is_unloaded()) return {};
                if (state->is_air()) continue;
                for (const auto& box : physics::collision_boxes(*state, bundle.schema.content_release)) {
                    if (x + box.max_x <= body.min_x + epsilon || x + box.min_x >= body.max_x - epsilon ||
                        z + box.max_z <= body.min_z + epsilon || z + box.min_z >= body.max_z - epsilon) continue;
                    const auto below = feet.y - (y + box.max_y);
                    if (below >= -epsilon) gap = std::min(gap, below);
                }
            }
    return gap;
}

// After a teleport from the ground, a stationary player's displacement is
// reset each tick but downward velocity persists until contact. Derive the
// period at a nearby surface once, independent of the idle time.
bool supported(std::optional<double> gap, std::optional<Tick> teleport, Tick now) {
    if (!gap || *gap <= epsilon) return true;
    if (!teleport) return false;
    const auto elapsed = now - *teleport - 1;
    if (elapsed <= 1) return true;
    if (*gap > 0.6125) return false;
    Tick period = 1;
    double speed = 0.08 * 0.98f;
    while (speed <= *gap) {
        speed = (speed + 0.08) * 0.98f;
        ++period;
    }
    return (elapsed - 1) % period == 0;
}
} // namespace

bool Sessions::grounded_departure(const runtime::Engine& engine, const AvatarView& avatar) const {
    if (!avatar.previous) return false;
    const auto gap = floor_gap(bundle_, engine, avatar.previous->dimension,
                               avatar.flight.last.value_or(avatar.previous->position));
    return gap && *gap <= epsilon;
}

void Sessions::flight_report(const runtime::Engine& engine, const MotionReport& report) {
    auto client = clients_.find(report.id);
    if (client == clients_.end() || !client->second.avatar) return;
    auto& avatar = *client->second.avatar;
    auto& flight = avatar.flight;
    if (report.admission < flight.ignore_before) return;
    const auto level = players_.at(report.id).dimension;
    if (avatar.previous && avatar.previous->dimension != level) return;
    const auto last = std::exchange(flight.last, report.destination);
    const auto teleport = std::exchange(flight.grounded_teleport, {});
    if (!last && !avatar.previous) return;
    const auto from = last ? *last : avatar.previous->position;
    flight.hovering = report.destination.y - from.y >= -0.03125 &&
                      clear(bundle_, engine, level, report.destination, report.pose) &&
                      !supported(floor_gap(bundle_, engine, level, from), teleport, engine.time());
    if (!flight.hovering) flight.ticks = 0;
}

bool Sessions::flight_expired(AvatarView& view, const gameplay::PlayerAvatar& avatar) {
    auto& flight = view.flight;
    flight.last.reset();
    if (view.previous && view.previous->dimension != avatar.dimension) {
        flight.grounded_teleport.reset();
        flight.hovering = false;
        flight.ticks = 0;
    }
    if (!flight.hovering) return false;
    static const auto levitation = gameplay::effects::id("levitation").value();
    if (avatar.glide || !survival_like(avatar.game_mode) || gameplay::living::amplifier(avatar.living, levitation)) {
        flight = {};
        return false;
    }
    return ++flight.ticks > 80;
}
} // namespace circuit::view

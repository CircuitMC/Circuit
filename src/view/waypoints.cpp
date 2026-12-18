// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <utility>

namespace circuit::view {
using namespace contracts;
using net::ConnId;

bool Sessions::locator_enabled() const {
    return wire_.protocol() == 772 && !server_data_.empty() && avatars() &&
           gameplay::game_rule_value(bundle_, game_rules_, "locatorBar");
}

void Sessions::Locator::sample(const gameplay::PlayerInventory& inventory, bool teleport) {
    using namespace gameplay;
    const auto& body = *inventory.avatar;
    const auto head = inventory.slots[equipment::inventory_slot(equipment::Slot::head, body.held)].item;
    static const auto invisibility = effects::id("invisibility").value();
    concealed = living::amplifier(body.living, invisibility).has_value() ||
                head == items::carved_pumpkin || head == items::skeleton_skull || head == items::player_head;
    feet = body.position;
    position = block_of(feet);
    spectator = body.game_mode == 3;
    relocated = teleport;
}

Sessions::Locator::State Sessions::Locator::state(const Player& p) const {
    return {position, p.view_distance, spectator, absent, concealed || p.sneaking,
            distant ? feet.x : 0., distant ? feet.z : 0.};
}

bool Sessions::Locator::camera_changed(const State& now) const {
    return !previous || chunk_of(previous->position) != chunk_of(now.position) ||
           previous->distance != now.distance || previous->spectator != now.spectator || previous->absent != now.absent;
}

void Sessions::begin_waypoints(const Player& p, Client& client, const gameplay::PlayerInventory* saved, net::Outbox& out) {
    if (!client.live_settings || wire_.protocol() != 772 || !offline_roster(p)) return;
    auto& locator = client.locator.emplace();
    locator.distant = bundle_.rules && bundle_.rules->id == portal_rules;
    locator.feet = p.position;
    locator.position = block_of(p.position);
    locator.spectator = p.profile.game_mode == 3;
    if (saved && saved->avatar) {
        locator.sample(*saved, false);
        locator.absent = saved->avatar->living.dead;
    }
    if (!locator_enabled()) return;
    // This player is not yet in the roster. Retain the same order as player_info.
    for (auto other : listing_order_) waypoint(p, locator, players_.at(other), out);
}

namespace {
// Column distances from adjacent edges count neither player's own column.
// Keep the squared calculation wide even for opposite world borders.
bool precise_marker(ChunkPos a, ChunkPos b, int radius) {
    const auto gap = [](int n) -> std::int64_t { return std::max(std::abs(n) - 1, 0); };
    const auto x = gap(a.x - b.x), z = gap(a.z - b.z);
    return x * x + z * z < radius * radius;
}

float bearing(double x, double z) {
    // Near-axis measurements resolve 1/256 intervals in the normalized
    // short side. Approximate the reciprocal length with a linear estimate
    // of log2 and a single Newton step. The bias fits recorded bearings.
    constexpr double bias = .06755;
    const double squared = x * x + z * z;
    int power{};
    const double fraction = std::frexp(squared, &power);
    const double exponent = (2 - power) * .5 - fraction - bias;
    const double integral = std::floor(exponent);
    double scale = std::ldexp(1 + (exponent - integral), static_cast<int>(integral));
    scale *= 1.5 - .5 * squared * scale * scale;

    // Interpolate from the nearest sine sample in the first octant.
    // The determinant gives the sine of the small angle left to add.
    const auto [small, large] = std::minmax({std::abs(x), std::abs(z)});
    const double u = scale * small, v = scale * large;
    const double anchor = std::floor(u * 256 + .5) / 256;
    const double sine = u * std::sqrt(1 - anchor * anchor) - v * anchor;
    double radians = std::asin(anchor) + sine * (1 + sine * sine / 6);
    if (std::abs(x) > std::abs(z)) radians = std::numbers::pi / 2 - radians;
    if (z < 0) radians = std::numbers::pi - radians;
    return static_cast<float>(x > 0 ? -radians : radians);
}
} // namespace

// Before body motion, false stops this viewer at a relationship that
// must stay in the ordinary admission-ordered reconciliation pass.
bool Sessions::waypoint(const Player& viewer, Locator& receiver, const Player& subject, net::Outbox& out, bool before_motion) {
    const auto& target = clients_.at(subject.id).locator;
    if (!target || subject.id == viewer.id) return false;
    if (before_motion && (!receiver.previous || !target->previous || receiver.previous->absent || target->previous->absent ||
                          receiver.position != block_of(viewer.position) || target->position != block_of(subject.position)))
        return false;
    const auto uuid = subject.profile.uuid;
    const auto pos = target->position;
    const auto center = chunk_of(receiver.position);
    const auto column = chunk_of(pos);
    if (viewer.dimension != subject.dimension || receiver.absent || target->absent || target->concealed ||
        subject.sneaking ||
        (target->spectator && !receiver.spectator) ||
        (!receiver.distant && chebyshev_distance(center, column) > viewer.view_distance)) {
        if (!before_motion && receiver.visible.erase(subject.id)) out.send(viewer.id, wire_.untrack_player(uuid));
        return false;
    }
    const auto it = receiver.visible.find(subject.id);
    const auto* old = it == receiver.visible.end() ? nullptr : &it->second;
    const auto* block = old ? std::get_if<BlockPos>(old) : nullptr;
    if (block && *block == pos) return true;
    const auto* coarse = old ? std::get_if<ChunkPos>(old) : nullptr;
    const bool neighbor = coarse && chebyshev_distance(*coarse, column) <= 1;
    // A continuing marker only gains precision once the previous camera
    // also covered its column. A new marker always uses the current camera.
    const bool retain = old && receiver.previous &&
                        !precise_marker(chunk_of(receiver.previous->position), neighbor ? *coarse : column,
                                        receiver.previous->distance);
    if (!receiver.distant || (!retain && precise_marker(center, column, viewer.view_distance))) {
        const bool adjacent = block && std::abs(pos.x - block->x) + std::abs(pos.y - block->y) + std::abs(pos.z - block->z) == 1;
        const bool update = block && (!target->relocated || adjacent);
        out.send(viewer.id, wire_.player_waypoint(uuid, {pos.x, pos.y, pos.z}, update));
        receiver.visible.insert_or_assign(subject.id, pos);
        return true;
    }
    const auto* angle = old ? std::get_if<float>(old) : nullptr;
    const double dx = target->feet.x - receiver.feet.x, dz = target->feet.z - receiver.feet.z;
    // New subscriptions switch at 332 horizontal blocks. Consecutive
    // neighbor updates can keep the same representation beyond that radius.
    constexpr double column_range = 332;
    if (neighbor || dx * dx + dz * dz <= column_range * column_range) {
        if (coarse && *coarse == column) return true;
        out.send(viewer.id, wire_.chunk_waypoint(uuid, column.x, column.z, neighbor));
        receiver.visible.insert_or_assign(subject.id, column);
        return true;
    }
    const float next = bearing(dx, dz);
    constexpr float half_degree = std::numbers::pi_v<float> / 360;
    if (angle && std::abs(next - *angle) < half_degree) return true;
    out.send(viewer.id, wire_.azimuth_waypoint(uuid, next, angle != nullptr));
    receiver.visible.insert_or_assign(subject.id, next);
    return true;
}

void Sessions::retire_waypoints(const Player& p, bool replace, net::Outbox& out) {
    if (replace) {
        auto& own = clients_.at(p.id).locator;
        if (!own) return;
        for (auto peer : listing_order_)
            if (own->visible.contains(peer)) out.send(p.id, wire_.untrack_player(players_.at(peer).profile.uuid));
        own->visible.clear();
        own->previous.reset();
    }
    for (auto& [viewer, c] : clients_)
        if (c.locator && c.locator->visible.erase(p.id)) out.send(viewer, wire_.untrack_player(p.profile.uuid));
}

void Sessions::publish_waypoints(std::span<const ConnId> changed, bool enabled, net::Outbox& out) {
    if (wire_.protocol() != 772 || server_data_.empty() || !avatars()) return;
    if (!enabled) changed = listing_order_;
    for (auto id : changed) {
        auto& current = clients_.at(id).locator;
        if (!current) continue;
        if (!enabled) {
            for (const auto& [peer, _] : current->visible)
                out.send(id, wire_.untrack_player(players_.at(peer).profile.uuid));
            current->visible.clear();
            current->previous.reset();
            continue;
        }
        const auto& p = players_.at(id);
        const auto now = current->state(p);
        const bool camera = current->camera_changed(now);
        const bool moved = current->previous &&
                           (current->previous->x != now.x || current->previous->z != now.z);
        // Receiver and source changes can coincide. The per-connection cache
        // deduplicates those edges, including a new body at the old position.
        for (auto peer : listing_order_) {
            if (peer == id) continue;
            const auto& other = players_.at(peer);
            auto& receiver = clients_.at(peer).locator;
            if (!receiver) continue;
            if (camera || moved) waypoint(p, *current, other, out);
            waypoint(other, *receiver, p, out);
        }
        current->previous = now;
    }
}
} // namespace circuit::view

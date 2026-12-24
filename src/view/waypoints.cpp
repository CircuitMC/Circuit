// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "waypoint_targets.hpp"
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
    settings = body.locator.read();
    feet = body.position;
    position = block_of(feet);
    spectator = body.game_mode == 3;
    relocated = teleport;
}

Sessions::Locator::State Sessions::Locator::state(const Player& p) const {
    return {position, p.view_distance, spectator, absent, concealed || p.sneaking,
            distant ? feet.x : 0., distant ? feet.z : 0., distant ? feet.y : 0.,
            settings.sending(true), settings.receiving(), icon, revision};
}

bool Sessions::Locator::camera_changed(const State& now) const {
    return !previous || chunk_of(previous->position) != chunk_of(now.position) ||
           previous->distance != now.distance || previous->receive != now.receive || previous->spectator != now.spectator || previous->absent != now.absent;
}

void Sessions::begin_waypoints(const Player& p, Client& client, const gameplay::PlayerInventory* saved, net::Outbox& out) {
    if (!client.live_settings || wire_.protocol() != 772 || !current_roster(p)) return;
    auto& locator = client.locator.emplace();
    locator.distant = bundle_.rules && bundle_.rules->id == portal_rules;
    locator.feet = p.position;
    locator.position = block_of(p.position);
    locator.spectator = p.profile.game_mode == 3;
    if (saved && saved->avatar) {
        locator.sample(*saved, false);
        locator.absent = saved->avatar->living.dead;
    }
    locator.icon = waypoint_edit::styled(locator.settings, p.profile.name, scores_ ? &scores_->board() : nullptr);
    if (!locator_enabled()) return;
    // This player is not yet in the roster. Retain the same order as player_info.
    for (auto other : listing_order_) waypoint(p, locator, players_.at(other), out);
}

namespace {
// Column distances from adjacent edges count neither player's own column.
// Keep the squared calculation wide even for opposite world borders.
bool in_range(Vec3 eye, Vec3 feet, double range) {
    const auto x = feet.x - eye.x, y = feet.y - eye.y, z = feet.z - eye.z;
    return x * x + y * y + z * z < range * range;
}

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
    const auto center = chunk_of(receiver.position);
    const auto column = chunk_of(target->position);
    if (viewer.dimension != subject.dimension || receiver.absent || target->absent || target->concealed ||
        subject.sneaking ||
        !in_range(receiver.feet, target->feet, std::min(receiver.settings.receiving(), target->settings.sending(true))) ||
        (target->spectator && !receiver.spectator) ||
        (!receiver.distant && chebyshev_distance(center, column) > viewer.view_distance)) {
        if (!before_motion && receiver.visible.erase(subject.id)) out.send(viewer.id, wire_.untrack_player(uuid));
        return false;
    }
    return mark_waypoint(viewer, receiver, receiver.visible[subject.id], uuid, target->feet,
                         target->icon, target->relocated, target->revision, out);
}

bool Sessions::mark_waypoint(const Player& viewer, const Locator& receiver, Locator::Marker& marker, protocol::Uuid uuid,
                             Vec3 feet, const LocatorIcon& icon, bool relocated, std::uint64_t revision, net::Outbox& out) {
    const auto pos = block_of(feet);
    const auto center = chunk_of(receiver.position), column = chunk_of(pos);
    if (marker.position.index() && (marker.icon != icon || marker.uuid != uuid || marker.revision != revision)) {
        out.send(viewer.id, wire_.untrack_player(marker.uuid));
        marker.position = std::monostate{};
    }
    marker.uuid = uuid;
    marker.revision = revision;
    marker.icon = icon;
    const auto* old = marker.position.index() ? &marker.position : nullptr;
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
        const bool update = block && (!relocated || adjacent);
        out.send(viewer.id, wire_.player_waypoint(uuid, {pos.x, pos.y, pos.z}, update, icon));
        marker.position = pos;
        return true;
    }
    const auto* angle = old ? std::get_if<float>(old) : nullptr;
    const double dx = feet.x - receiver.feet.x, dz = feet.z - receiver.feet.z;
    // New subscriptions switch at 332 horizontal blocks. Consecutive
    // neighbor updates can keep the same representation beyond that radius.
    constexpr double column_range = 332;
    if (neighbor || dx * dx + dz * dz <= column_range * column_range) {
        if (coarse && *coarse == column) return true;
        out.send(viewer.id, wire_.chunk_waypoint(uuid, column.x, column.z, neighbor, icon));
        marker.position = column;
        return true;
    }
    const float next = bearing(dx, dz);
    constexpr float half_degree = std::numbers::pi_v<float> / 360;
    if (angle && std::abs(next - *angle) < half_degree) return true;
    out.send(viewer.id, wire_.azimuth_waypoint(uuid, next, angle != nullptr, icon));
    marker.position = next;
    return true;
}

void Sessions::retire_waypoints(const Player& p, bool replace, net::Outbox& out) {
    if (replace) {
        auto& own = clients_.at(p.id).locator;
        if (!own) return;
        for (auto peer : listing_order_)
            if (own->visible.contains(peer)) out.send(p.id, wire_.untrack_player(players_.at(peer).profile.uuid));
        own->visible.clear();
        for (const auto& [_, actor] : own->actors) out.send(p.id, wire_.untrack_player(actor.uuid));
        own->actors.clear();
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
            for (const auto& [_, actor] : current->actors) out.send(id, wire_.untrack_player(actor.uuid));
            current->actors.clear();
            current->previous.reset();
            continue;
        }
        const auto& p = players_.at(id);
        const auto now = current->state(p);
        const bool camera = current->camera_changed(now);
        const bool moved = current->previous &&
                           (current->previous->x != now.x || current->previous->z != now.z || current->previous->y != now.y);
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

void Sessions::publish_transmitters(const runtime::Engine& engine, net::Outbox& out) {
    if (bundle_.protocol != 772 || !bundle_.rules || bundle_.rules->id != portal_rules) return;
    const bool active = !listing_order_.empty() && locator_enabled();
    view_.watch_transmitters(engine, active);
    if (!active) return;
    const auto& index = view_.transmitters();
    const auto* board = scores_ ? &scores_->board() : nullptr;
    for (const auto id : listing_order_) {
        auto& receiver = clients_.at(id).locator;
        if (!receiver || (index.empty() && receiver->actors.empty())) continue;
        const auto& p = players_.at(id);
        const auto accepts = [&](const auto& pair) {
            const auto& [key, source] = pair;
            return !receiver->absent && p.dimension == key.first &&
                   in_range(receiver->feet, source.position,
                            std::min(receiver->settings.receiving(), source.settings.sending(false)));
        };
        std::erase_if(receiver->actors, [&](const auto& pair) {
            const auto found = index.find(pair.first);
            if (found != index.end() && accepts(*found)) return false;
            out.send(id, wire_.untrack_player(pair.second.uuid));
            return true;
        });
        for (const auto& pair : index) {
            if (!accepts(pair)) continue;
            const auto& [key, source] = pair;
            const auto icon = waypoint_edit::styled(source.settings, source.holder, board);
            mark_waypoint(p, *receiver, receiver->actors[key], source.uuid, source.position,
                          icon, false, source.revision, out);
        }
    }
}
} // namespace circuit::view

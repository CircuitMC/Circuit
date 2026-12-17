// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <cstdlib>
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
    position = block_of(body.position);
    spectator = body.game_mode == 3;
    relocated = teleport;
}

Sessions::Locator::State Sessions::Locator::state(const Player& p) const {
    return {position, p.view_distance, spectator, absent, concealed || p.sneaking};
}

bool Sessions::Locator::camera_changed(const State& now) const {
    return !previous || chunk_of(previous->position) != chunk_of(now.position) ||
           previous->distance != now.distance || previous->spectator != now.spectator || previous->absent != now.absent;
}

void Sessions::begin_waypoints(const Player& p, Client& client, const gameplay::PlayerInventory* saved, net::Outbox& out) {
    if (!client.live_settings || wire_.protocol() != 772 || !offline_roster(p)) return;
    auto& locator = client.locator.emplace();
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

// Before body motion, false stops this viewer at a relationship that
// must stay in the ordinary admission-ordered reconciliation pass.
bool Sessions::waypoint(const Player& viewer, Locator& receiver, const Player& subject, net::Outbox& out, bool before_motion) {
    const auto& target = clients_.at(subject.id).locator;
    if (!target || subject.id == viewer.id) return false;
    if (before_motion && (!receiver.previous || !target->previous || receiver.previous->absent || target->previous->absent ||
                          receiver.position != block_of(viewer.position) || target->position != block_of(subject.position)))
        return false;
    const auto uuid = subject.profile.uuid;
    // Local block positions only. Outside the configured camera square a
    // client may need coarser information. Never disclose an exact position there.
    const auto pos = target->position;
    if (receiver.absent || target->absent || target->concealed || subject.sneaking ||
        (target->spectator && !receiver.spectator) ||
        chebyshev_distance(chunk_of(receiver.position), chunk_of(pos)) > viewer.view_distance) {
        if (!before_motion && receiver.visible.erase(subject.id)) out.send(viewer.id, wire_.untrack_player(uuid));
        return false;
    }
    auto [it, added] = receiver.visible.try_emplace(subject.id, pos);
    if (!added && it->second == pos) return true;
    const auto old = std::exchange(it->second, pos);
    const bool adjacent = std::abs(pos.x - old.x) + std::abs(pos.y - old.y) + std::abs(pos.z - old.z) == 1;
    out.send(viewer.id, wire_.player_waypoint(uuid, {pos.x, pos.y, pos.z}, !added && (!target->relocated || adjacent)));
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
        // Receiver and source changes can coincide. The per-connection cache
        // deduplicates those edges, including a new body at the old position.
        for (auto peer : listing_order_) {
            if (peer == id) continue;
            const auto& other = players_.at(peer);
            auto& receiver = clients_.at(peer).locator;
            if (!receiver) continue;
            if (camera) waypoint(p, *current, other, out);
            waypoint(other, *receiver, p, out);
        }
        current->previous = now;
    }
}
} // namespace circuit::view

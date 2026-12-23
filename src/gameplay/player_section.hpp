// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <vector>

namespace circuit::gameplay::detail {

// The observed section traversal compares signed X, then nonnegative
// before negative Z and Y. Retain the ordinary player map for all other
// queries. Crossing a section boundary moves a player to the back.
inline auto player_section(contracts::Vec3 point) {
    const auto x = std::floor(point.x / 16);
    const auto y = std::floor(point.y / 16);
    const auto z = std::floor(point.z / 16);
    return std::tuple{x, z < 0, z, y < 0, y};
}

using ArrivalKey = std::tuple<std::uint64_t, bool, contracts::PlayerKey>;

inline ArrivalKey arrival_order(const Presence& p) { return {p.arrival, false, p.player}; }
inline ArrivalKey arrival_order(const Entity& e) { return {e.undead().arrival(), true, {0, e.id.value}}; }

using Online = std::map<contracts::PlayerKey, Presence>;

// Either a player or a loot-collecting mob is entering this section. The
// supplied visitor gives the runtime an opportunity to confine reads to
// the destination column. It dirties a column only for a changed mob.
template<class Visit>
std::uint64_t enter_section(Online& players, const Visit& occupants, contracts::Vec3 at,
                            contracts::PlayerKey player = {}, contracts::EntityId mob = {}) {
    const auto section = player_section(at);
    const auto each = [&](auto visit) {
        for (auto& [key, p] : players)
            if (key != player && player_section(p.position) == section)
                visit(arrival_order(p), p.arrival);
        occupants(at, [&](Entity& e) {
            if (e.id == mob || !e.undead_family() || !e.undead().can_pick_up_loot ||
                player_section(e.position) != section) return false;
            auto rank = e.undead().arrival();
            if (!visit(arrival_order(e), rank)) return false;
            e.undead().set_arrival(rank);
            return true;
        });
    };
    std::uint64_t next{};
    bool full{};
    each([&](ArrivalKey key, std::uint64_t&) {
        const auto value = std::get<0>(key);
        if (value == UINT64_MAX) full = true;
        else next = std::max(next, value + 1);
        return false;
    });
    if (!full) return next;

    // Compact only on overflow. Equal legacy zeros sort by player key,
    // then mob identity, just as a dispenser would choose them.
    std::vector<ArrivalKey> peers;
    each([&](ArrivalKey key, std::uint64_t&) { peers.push_back(key); return false; });
    std::ranges::sort(peers);
    each([&](ArrivalKey key, std::uint64_t& value) {
        const auto rank = static_cast<std::uint64_t>(std::ranges::lower_bound(peers, key) - peers.begin());
        if (rank == value) return false;
        value = rank;
        return true;
    });
    return peers.size();
}

template<class Visit>
void update_presence(Online& players, const Visit& occupants, Presence& current, Presence next, bool arriving = false) {
    next.arrival = arriving || player_section(current.position) != player_section(next.position)
        ? enter_section(players, occupants, next.position, next.player) : current.arrival;
    current = next;
}

template<class Visit>
void move_presence(Online& players, const Visit& occupants, Presence& player,
                   contracts::Vec3 position, bool arriving = false) {
    auto moved = player;
    moved.position = position;
    update_presence(players, occupants, player, moved, arriving);
}

template<class Visit>
bool add_presence(Online& players, const Visit& occupants, const Presence& p) {
    auto [entry, added] = players.try_emplace(p.player);
    if (added) update_presence(players, occupants, entry->second, p, true);
    return added;
}

template<class Visit>
void order_mob(Online& players, const Visit& occupants, Entity& e, contracts::Vec3 to, bool arriving = false) {
    if (!e.undead_family() || !e.undead().can_pick_up_loot) return;
    if (arriving || player_section(e.position) != player_section(to))
        e.undead().set_arrival(enter_section(players, occupants, to, {}, e.id));
}

} // namespace circuit::gameplay::detail

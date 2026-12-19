// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>

namespace circuit::view {
[[nodiscard]] inline const gameplay::SnowballThrow* player_throw(const gameplay::Entity& entity) {
    using enum gameplay::EntityKind;
    switch (entity.kind) {
    case snowball: return entity.snowball().thrown ? &*entity.snowball().thrown : nullptr;
    case egg: return entity.egg().thrown ? &*entity.egg().thrown : nullptr;
    case ender_pearl: return entity.ender_pearl().thrown ? &*entity.ender_pearl().thrown : nullptr;
    case splash: return entity.splash().thrown ? &*entity.splash().thrown : nullptr;
    case experience_bottle: return entity.experience_bottle().thrown ? &*entity.experience_bottle().thrown : nullptr;
    default: return nullptr;
    }
}

// Returning a player's cursor can produce other records, including
// drops in the level being left. Keep the projectile root across them.
[[nodiscard]] inline bool pearl_follows(const contracts::TraceRecord& before, const contracts::TraceRecord& after) {
    auto key = before.key;
    if (key.phase != contracts::Phase::entities || !key.root || key.seq >= after.key.seq) return false;
    key.seq = after.key.seq;
    return key == after.key && before.dimension == after.dimension;
}

[[nodiscard]] inline contracts::PlayerKey pearl_owner(const contracts::TraceRecord* hit,
                                                      const contracts::TraceRecord& arrival) {
    if (!hit || hit->kind != contracts::TraceKind::pearl_hit || hit->a != hit->key.root ||
        arrival.kind != contracts::TraceKind::pearl_arrival || !pearl_follows(*hit, arrival))
        throw std::logic_error("unmatched pearl arrival");
    return {hit->b, hit->c};
}

// A value that merged into an existing orb has no birth records. Only
// consume the actual appearances contiguous with this bottle impact.
[[nodiscard]] inline std::size_t bottle_awards(std::span<const contracts::TraceRecord> events) {
    using enum contracts::TraceKind;
    if (events.empty()) throw std::logic_error("missing bottle impact");
    const auto& hit = events.front();
    if (hit.kind != bottle_hit || hit.key.phase != contracts::Phase::entities || !hit.a ||
        hit.a != hit.key.root || (hit.b && hit.b < 3) || hit.b > 11 || hit.c > 2)
        throw std::logic_error("invalid bottle impact");
    auto next = hit.key;
    auto points = hit.b;
    std::size_t i = 1;
    for (; i < events.size() && events[i].kind == entity_spawned; i += 3) {
        const auto& orb = events[i];
        if (events.size() - i < 3 || orb.key.seq > std::numeric_limits<std::uint32_t>::max() - 2 ||
            orb.key.seq <= next.seq || orb.key.seq - next.seq < 2)
            throw std::logic_error("incomplete bottle reward");
        // Each denomination consumes one merge draw. The visible stream
        // omits that record but keeps its sequence number, including draws
        // for values that merged into a nearby orb.
        while (++next.seq < orb.key.seq) {
            if (!points) throw std::logic_error("inconsistent bottle value");
            const auto value = points >= 7 ? 7u : points >= 3 ? 3u : 1u;
            points -= value;
            if (next.seq + 1 == orb.key.seq && value != static_cast<std::uint32_t>(orb.b))
                throw std::logic_error("wrong bottle denomination");
        }
        for (auto j = i; j < i + 3; ++j) {
            if (j != i) ++next.seq;
            if (events[j].key != next || events[j].dimension != hit.dimension || events[j].pos != orb.pos)
                throw std::logic_error("unlinked bottle reward");
        }
        if (!orb.a || orb.a == hit.a || (orb.b >> 32) != 1 ||
            orb.c != std::to_underlying(gameplay::EntityKind::experience_orb) ||
            events[i + 1].kind != entity_spawn_position || events[i + 2].kind != entity_spawn_velocity)
            throw std::logic_error("invalid bottle reward");
        for (std::size_t j = 1; j < i; j += 3)
            if (events[j].a == orb.a) throw std::logic_error("duplicate bottle reward");
    }
    return i;
}
} // namespace circuit::view

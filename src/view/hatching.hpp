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
// An animal contact can precede a hatch. Both the damage source and the
// first appearance of every chick must belong to this same egg.
[[nodiscard]] inline std::size_t hatch_impact(std::span<const contracts::TraceRecord> events, int protocol) {
    using enum contracts::TraceKind;
    if (events.empty()) throw std::logic_error("missing hatch");
    const auto& hatch = events.front();
    if (hatch.kind != egg_hatched || hatch.key.phase != contracts::Phase::entities || !hatch.a ||
        hatch.a != hatch.key.root || (hatch.b != 1 && hatch.b != 4) ||
        hatch.c > 2 || (hatch.c && protocol != 772))
        throw std::logic_error("invalid hatch");
    const auto impact = 1 + 3 * static_cast<std::size_t>(hatch.b);
    auto next = hatch.key;
    if (events.size() <= impact || next.seq > std::numeric_limits<std::uint32_t>::max() - impact)
        throw std::logic_error("incomplete hatch");
    for (std::size_t i = 1; i <= impact; ++i) {
        ++next.seq;
        if (events[i].key != next || events[i].dimension != hatch.dimension)
            throw std::logic_error("unlinked hatch");
    }
    for (std::size_t i = 1; i < impact; i += 3) {
        const auto& add = events[i];
        if (add.kind != entity_spawned || add.c != std::to_underlying(gameplay::EntityKind::chicken) ||
            !add.a || add.a == hatch.a || events[i + 1].kind != entity_spawn_position ||
            events[i + 2].kind != entity_spawn_velocity ||
            events[i + 1].pos != add.pos || events[i + 2].pos != add.pos)
            throw std::logic_error("invalid chick appearance");
        for (std::size_t j = 1; j < i; j += 3)
            if (add.a == events[j].a) throw std::logic_error("duplicate chick");
    }
    const auto& hit = events[impact];
    if (hit.kind != egg_hit || hit.a != hatch.a || hit.pos != hatch.pos || std::uint32_t(hit.c) > 2)
        throw std::logic_error("missing egg impact");
    return impact;
}
} // namespace circuit::view

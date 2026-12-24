// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <bit>
#include <cmath>

namespace circuit::contracts::cart_event {

inline bool victim(const TraceRecord& e) {
    if (!e.a || e.a == UINT64_MAX || e.key.phase != Phase::entities) return false;
    if (e.kind == TraceKind::player_cart_blast_source) return e.b || e.c;
    return e.kind == TraceKind::cart_blast_source && !e.c && e.b != e.a && e.b != UINT64_MAX;
}

inline bool detonation(const TraceRecord& source, const TraceRecord& blast) {
    if (source.kind != TraceKind::cart_blast_source || !source.a || source.a == UINT64_MAX ||
        source.key.phase != Phase::entities || source.c != 1 || source.b > UINT32_MAX ||
        blast.kind != TraceKind::explosion || source.dimension != blast.dimension || source.pos != blast.pos)
        return false;
    const auto power = std::bit_cast<float>(static_cast<std::uint32_t>(source.b));
    auto next = source.key;
    ++next.seq;
    return !std::signbit(power) && std::isfinite(power) && power <= 1088.f && next == blast.key;
}

inline std::optional<Vec3> priming(const TraceRecord& e) {
    if (e.kind != TraceKind::cart_primed || !e.a || e.a == UINT64_MAX ||
        static_cast<std::uint32_t>(e.c) != std::bit_cast<std::uint32_t>(1.f)) return {};
    const auto coord = [](std::uint64_t bits) {
        return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(bits)) / 8.;
    };
    const auto inside = [](double x, std::int32_t cell) {
        return x >= cell && (cell < 0 ? x <= cell + 1. : x < cell + 1.);
    };
    const Vec3 p{coord(e.b >> 32), coord(e.c >> 32), coord(e.b)};
    if (!inside(p.x, e.pos.x) || !inside(p.y, e.pos.y) || !inside(p.z, e.pos.z)) return {};
    return p;
}

} // namespace circuit::contracts::cart_event

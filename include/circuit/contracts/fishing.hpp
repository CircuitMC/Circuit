// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/contact_position.hpp>

namespace circuit::contracts::fishing_event {

[[nodiscard]] constexpr float lower(std::uint64_t words) noexcept {
    return std::bit_cast<float>(static_cast<std::uint32_t>(words));
}

[[nodiscard]] inline bool sound(const TraceRecord& e) noexcept {
    if (!e.a || e.a == UINT64_MAX || !within_border(e.pos) || e.pos.y < -4096 || e.pos.y > 4098) return false;
    if (e.kind == TraceKind::fishing_splash) {
        const auto volume = lower(e.b >> 32);
        return e.key.phase == Phase::entities && e.key.root == e.a &&
               volume >= 0 && volume <= 1 && lower(e.b) >= .6f && lower(e.b) <= 1.4f &&
               contact_position::valid(e) && (e.c & 255) == 1;
    }
    if (e.kind == TraceKind::fishing_bite) {
        if (e.key.phase != Phase::entities || e.key.root != e.a || !(lower(e.c) >= .6f && lower(e.c) <= 1.4f))
            return false;
    } else if (e.key.phase != Phase::commands ||
               (e.kind != TraceKind::fishing_cast && e.kind != TraceKind::fishing_reel) ||
               !(lower(e.c) >= .33f && lower(e.c) <= .5f)) return false;
    const auto fits = [](std::int32_t cell, std::int32_t eighths) {
        const auto d = eighths - std::int64_t{cell} * 8;
        return cell < 0 ? d >= 0 && d <= 8 : d >= 0 && d < 8;
    };
    return fits(e.pos.x, static_cast<std::int32_t>(e.b >> 32)) &&
           fits(e.pos.y, static_cast<std::int32_t>(e.c >> 32)) &&
           fits(e.pos.z, static_cast<std::int32_t>(e.b));
}

[[nodiscard]] inline std::optional<Vec3> particles(const TraceRecord& bite, const TraceRecord& point) noexcept {
    if (bite.kind != TraceKind::fishing_bite || !sound(bite) || bite.key.seq == UINT32_MAX ||
        point.kind != TraceKind::fishing_particles || bite.dimension != point.dimension || bite.pos != point.pos)
        return {};
    auto key = bite.key;
    ++key.seq;
    if (key != point.key) return {};
    const Vec3 origin{std::bit_cast<double>(point.a), std::bit_cast<double>(point.b), std::bit_cast<double>(point.c)};
    if (!within_border(origin) || origin.y < -4096 || origin.y > 4098 || block_of(origin) != point.pos) return {};
    const auto fits = [](double p, std::uint64_t eighths) {
        return static_cast<std::int32_t>(p * 8) == static_cast<std::int32_t>(eighths);
    };
    if (!fits(origin.x, bite.b >> 32) || !fits(origin.y, bite.c >> 32) || !fits(origin.z, bite.b)) return {};
    return origin;
}

// An entity pull is ordered as status, removal, optional break,
// retrieve, target, velocity. A player pull ends at retrieve.
[[nodiscard]] inline std::optional<Vec3> impulse(std::span<const TraceRecord> events) noexcept {
    using enum TraceKind;
    if (events.size() != 5 && events.size() != 6) return {};
    const auto& pull = events.front();
    if (pull.kind != fishing_pull || pull.b || pull.c || events[1].kind != entity_removed ||
        events[1].a != pull.a || events[1].pos != pull.pos || (events.size() == 6 && events[2].kind != player_bow_broken))
        return {};
    auto key = pull.key;
    for (const auto& event : events.subspan(1)) {
        if (key.seq == UINT32_MAX) return {};
        ++key.seq;
        if (event.key != key || event.dimension != pull.dimension) return {};
    }
    const auto& reel = events[events.size() - 3];
    const auto& target = events[events.size() - 2];
    const auto& motion = events.back();
    if (reel.kind != fishing_reel || !sound(reel) || reel.a != pull.a ||
        target.kind != fishing_pull_entity || target.a != pull.a || !target.b || target.b == UINT64_MAX ||
        target.b == pull.a || target.c || motion.kind != fishing_impulse || target.pos != motion.pos ||
        !within_border(target.pos)) return {};
    const Vec3 speed{bits_double(motion.a), bits_double(motion.b), bits_double(motion.c)};
    if (!finite(speed)) return {};
    return speed;
}

} // namespace circuit::contracts::fishing_event

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/contact_position.hpp>

namespace circuit::contracts::creeper_event {

enum class Action : std::uint8_t { start = 1, flint = 2, charge = 3, cancel = 4 };

[[nodiscard]] inline std::uint64_t payload(Action action, Vec3 feet) noexcept {
    if (action < Action::start || action > Action::cancel) return 0;
    return contact_position::encode(static_cast<std::uint8_t>(action), feet);
}

inline constexpr std::uint64_t broken = 1ULL << 32;
inline constexpr std::uint64_t offhand = 1ULL << 33;

[[nodiscard]] constexpr float pitch(const TraceRecord& e) noexcept {
    return std::bit_cast<float>(static_cast<std::uint32_t>(e.b));
}

[[nodiscard]] constexpr Action action(const TraceRecord& e) noexcept {
    if (e.kind != TraceKind::creeper_fuse || !e.a || e.a == UINT64_MAX || !contact_position::valid(e) ||
        (e.b >> 34) || (e.b && !(pitch(e) > 0.f && pitch(e) <= 4.f))) return {};
    const auto code = static_cast<Action>(e.c & 255);
    if (code == Action::flint || code == Action::charge) {
        if ((e.b & broken) && code != Action::flint) return {};
        return e.key.phase == Phase::commands && pitch(e) >= .8f && pitch(e) <= 1.2f ? code : Action{};
    }
    if ((e.b >> 32) || e.key.phase != Phase::entities || e.key.root != e.a) return {};
    return code == Action::start || (code == Action::cancel && !e.b) ? code : Action{};
}

// The igniter is separate from the sound. A creative use need
// not leave a slot record, and the sound excludes the acting player.
[[nodiscard]] constexpr bool ignition(const TraceRecord& source, const TraceRecord& use) noexcept {
    const auto code = action(use);
    auto key = source.key;
    if (source.kind != TraceKind::creeper_igniter || (!source.b && !source.c) ||
        source.a != use.a || source.pos != use.pos || source.dimension != use.dimension ||
        key.seq >= use.key.seq || (code != Action::flint && code != Action::charge)) return false;
    key.seq = use.key.seq;
    return key == use.key;
}

// Charged explosions carry twice the configured radius. A zero
// radius still removes the actor and publishes the explosion.
[[nodiscard]] constexpr bool blast(const TraceRecord& source) noexcept {
    return source.kind == TraceKind::creeper_blast_source && source.a && source.a != UINT64_MAX &&
           source.key.phase == Phase::entities && source.key.root == source.a && source.c <= 1 &&
           (source.b <= 8 || (!(source.b & 1) && source.b <= 16)) && within_border(source.pos);
}

[[nodiscard]] constexpr bool mob_blast(TraceKind kind) noexcept {
    return kind == TraceKind::creeper_blast_source || kind == TraceKind::wither_blast_source;
}

[[nodiscard]] constexpr bool valid_mob_blast(const TraceRecord& source) noexcept {
    if (source.kind != TraceKind::wither_blast_source) return blast(source);
    return source.a && source.a != UINT64_MAX && source.key.phase == Phase::entities &&
           source.key.root == source.a && source.b == 7 && source.c <= 1 && within_border(source.pos);
}

using contact_position::origin;

} // namespace circuit::contracts::creeper_event

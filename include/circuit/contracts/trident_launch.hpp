// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <bit>
#include <cmath>
#include <optional>
#include <span>

namespace circuit::contracts {

// A silent drowned keeps the throw boundary: the first relative move
// must follow the complete projectile birth regardless of audibility.
enum class TridentCue { normal, silent };
[[nodiscard]] inline std::optional<TridentCue> trident_cue(
    std::span<const TraceRecord> records, std::uint64_t projectile_kind) noexcept {
    using enum TraceKind;
    if (records.size() != 4) return {};
    const auto& born = records[0];
    const auto& cue = records[3];
    if (born.kind != entity_spawned || !born.a || born.a == UINT64_MAX || born.c != projectile_kind ||
        records[1].kind != entity_spawn_position || records[1].pos != born.pos ||
        records[2].kind != entity_spawn_velocity || records[2].pos != born.pos ||
        cue.kind != trident_throw_sound || cue.a != born.a) return {};
    auto key = born.key;
    for (const auto& event : records.subspan(1))
        if (!++key.seq || event.key != key || event.dimension != born.dimension) return {};
    const auto word = static_cast<std::uint32_t>(cue.c);
    if (key.phase == Phase::entities) {
        if (!key.root || key.root == born.a) return {};
        if (!word) return TridentCue::silent; // positive zero only
    } else if (key.phase != Phase::commands) return {};
    const auto pitch = std::bit_cast<float>(word);
    if (!(pitch > 0) || !std::isfinite(pitch)) return {};
    return TridentCue::normal;
}

} // namespace circuit::contracts

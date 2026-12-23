// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/trial.hpp>
#include <bit>
#include <utility>

namespace circuit::contracts::trial_event {

enum class Sound : std::uint8_t {
    cage_open = 1, cage_close, unlock, bad_key, rewarded, vault_open, vault_eject, vault_close
};

[[nodiscard]] constexpr bool sound(const TraceRecord& r) noexcept {
    if (r.kind != TraceKind::trial_sound || r.a < 1 || r.a > std::to_underlying(Sound::vault_close) ||
        r.b > UINT32_MAX || r.c) return false;
    const auto code = static_cast<Sound>(r.a);
    const bool command = code == Sound::unlock || code == Sound::bad_key || code == Sound::rewarded;
    if (r.key.phase != (command ? Phase::commands : Phase::block_entities)) return false;
    const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(r.b));
    return code == Sound::vault_eject ? pitch >= .8f && pitch <= 1.2f : pitch == 1.f;
}

[[nodiscard]] constexpr bool event(const TraceRecord& r) noexcept {
    if (r.kind != TraceKind::trial_event || r.key.phase != Phase::block_entities || r.c) return false;
    switch (r.a) {
    case 3011: case 3012: case 3014: case 3015: case 3016: case 3020: return r.b <= 1;
    case 3013: case 3019: return r.b >= 1 && r.b <= trial::max_players;
    case 3017: return !r.b;
    default: return false;
    }
}
[[nodiscard]] constexpr bool item(const TraceRecord& r) noexcept {
    if (!r.a || r.a == UINT64_MAX) return false;
    if (r.kind == TraceKind::ominous_item_appears) {
        if (r.key.phase != Phase::block_entities || r.b > UINT32_MAX || r.c) return false;
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(r.b));
        return pitch >= .8f && pitch <= 1.2f;
    }
    if (r.key.phase != Phase::entities || r.a != r.key.root) return false;
    if (r.kind == TraceKind::ominous_item_ready) return !r.b && !r.c;
    return r.kind == TraceKind::ominous_item_launch &&
           (r.b == 3021 ? r.c == 1 : (r.b == 1004 || r.b == 1018 || r.b == 1051) && !r.c);
}
} // namespace circuit::contracts::trial_event

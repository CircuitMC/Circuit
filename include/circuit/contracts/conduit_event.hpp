// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/contact_position.hpp>

namespace circuit::contracts::conduit_event {

enum class Action : std::uint8_t { activate = 1, ambient, short_ambient, attack, deactivate };

[[nodiscard]] constexpr Action action(const TraceRecord& e) noexcept {
    return static_cast<Action>(static_cast<std::uint8_t>(e.c));
}

[[nodiscard]] constexpr bool sound(const TraceRecord& e) noexcept {
    if (e.kind != TraceKind::conduit_sound || e.key.phase != Phase::block_entities ||
        e.b || !contact_position::valid(e)) return false;
    if (action(e) == Action::attack) return e.a && e.a != UINT64_MAX;
    const auto at = contact_position::origin(e);
    return !e.a && action(e) >= Action::activate && action(e) <= Action::deactivate &&
           at.x == e.pos.x + .5 && at.y == e.pos.y + .5 && at.z == e.pos.z + .5;
}

// A blocked attack can play the sound without producing a wound. When
// there is a wound the block entity order cannot serve as a victim id.
[[nodiscard]] constexpr bool strike(const TraceRecord& e, const TraceRecord& origin,
                                    const TraceRecord& wound) noexcept {
    auto next = e.key;
    if (!sound(e) || action(e) != Action::attack || origin.kind != TraceKind::animal_arrow_sound ||
        wound.kind != TraceKind::animal_magic_hurt || e.a != origin.a || e.a != wound.a ||
        e.pos != origin.pos || e.pos != wound.pos || e.dimension != origin.dimension ||
        e.dimension != wound.dimension || (origin.c & (animal_arrow_event::wither | animal_arrow_event::instant_damage)))
        return false;
    ++next.seq;
    if (next != origin.key) return false;
    ++next.seq;
    return next == wound.key;
}

} // namespace circuit::contracts::conduit_event

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/contact_position.hpp>

namespace circuit::contracts::splash_extinguish {

enum class Subject : std::uint8_t { player = 1, neutral = 2, hostile = 3 };

[[nodiscard]] inline std::uint64_t payload(Subject subject, Vec3 origin) noexcept {
    if (subject < Subject::player || subject > Subject::hostile) return 0;
    return contact_position::encode(static_cast<std::uint8_t>(subject), origin);
}

[[nodiscard]] constexpr Subject subject(const TraceRecord& e) noexcept {
    if (e.kind != TraceKind::splash_extinguished || !contact_position::valid(e)) return {};
    const auto value = static_cast<Subject>(e.c & 255);
    if (value < Subject::player || value > Subject::hostile) return {};
    if (value != Subject::player && (!e.a || e.b)) return {};
    return value;
}

using contact_position::origin;

} // namespace circuit::contracts::splash_extinguish

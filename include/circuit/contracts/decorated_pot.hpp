// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>

namespace circuit::contracts::pot {

[[nodiscard]] constexpr bool valid(const TraceRecord& e) noexcept {
    if (e.kind == TraceKind::decorated_pot_wobble) return e.a <= 1 && !e.b && !e.c;
    if (e.kind != TraceKind::decorated_pot_use) return false;
    if (e.a == 2) return !e.b && !e.c;
    return e.a == 1 && e.b && e.b <= e.c && e.c <= 99;
}

} // namespace circuit::contracts::pot

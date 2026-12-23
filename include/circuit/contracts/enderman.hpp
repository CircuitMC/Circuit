// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/contact_position.hpp>

namespace circuit::contracts::enderman {

[[nodiscard]] constexpr bool teleport(const TraceRecord& from, const TraceRecord& to) noexcept {
    auto key = from.key;
    return from.kind == TraceKind::enderman_teleport && to.kind == from.kind &&
           from.dimension == to.dimension && ++key.seq && key == to.key &&
           from.a && from.a == to.a && from.b <= 1 && to.b == from.b &&
           (from.c & 255) == 1 && (to.c & 255) == 2 &&
           contact_position::valid(from) && contact_position::valid(to);
}

} // namespace circuit::contracts::enderman

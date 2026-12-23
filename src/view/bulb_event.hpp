// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/copper_bulb.hpp>

namespace circuit::view {
// A single command can toggle the same lamp several times. Check each
// cue against its own transition rather than the last state of the tick.
[[nodiscard]] inline bool bulb_edge(const contracts::TraceRecord& cue, const contracts::TraceRecord& edge) {
    if (cue.kind != contracts::TraceKind::copper_bulb_sound || cue.a > 1 || cue.b || cue.c ||
        edge.kind != contracts::TraceKind::block_changed || edge.a > UINT32_MAX || edge.b > UINT32_MAX || edge.c ||
        cue.dimension != edge.dimension || cue.pos != edge.pos || cue.key.tick != edge.key.tick ||
        cue.key.phase != edge.key.phase || cue.key.root != edge.key.root || cue.key >= edge.key) return false;
    const auto before = gameplay::BlockState::decode(static_cast<std::uint32_t>(edge.a));
    const auto after = gameplay::BlockState::decode(static_cast<std::uint32_t>(edge.b));
    return before && after && gameplay::bulb::rising(*before, *after, cue.a != 0);
}
} // namespace circuit::view

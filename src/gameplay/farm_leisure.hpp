// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::leisure {

// Notices whether a player is within 32 blocks. Without one a farm animal
// begins no new stroll after 100 turns, unless it is kept (creatures/idlers,
// creatures/pasture).
void attend(RuleContext&, const Entity&, AnimalLeisure&);
// A blow of this kind makes an animal run (the tag minecraft:panic_causes and
// creatures/flights). `source` are the flags of the trace record.
[[nodiscard]] bool frightens(contracts::TraceKind, std::uint32_t source) noexcept;
// Its turns of panic begin again. Only an animal that can walk has any.
void frighten(const contracts::VersionBundle&, AnimalPayload&) noexcept;
// It runs off or is about to, and neither food nor grass holds it.
[[nodiscard]] inline bool fleeing(const AnimalPayload& a) noexcept { return a.leisure.panic || a.leisure.way == AnimalLeisure::Way::flight; }
// One turn of an animal that nothing else occupies: the push along its way,
// for the caller to move it. False: it stands. `deciding` is every second
// turn, as for its other choices.
[[nodiscard]] bool advance(RuleContext&, Entity&, AnimalPayload& next, bool deciding);

} // namespace circuit::gameplay::detail::leisure

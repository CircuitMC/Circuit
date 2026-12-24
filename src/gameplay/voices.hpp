// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>

// The sound a creature makes from time to time without a cause. A pause of
// fixed length follows each sound, a hit starts it over, and afterwards the
// chance grows by a thousandth per tick: 5346 gaps between two sounds of ten
// of a kind on both official servers have this distribution, and a creature
// that has just appeared starts without the pause.
namespace circuit::gameplay::detail::voices {

// Ticks after a sound in which there is no other; zero for a silent kind.
[[nodiscard]] unsigned pause(EntityKind) noexcept;
// Before the turn of the creature. Draws nothing from its private stream or
// the level's, so that a sound changes nothing else.
void speak(RuleContext&, EntityId);

} // namespace circuit::gameplay::detail::voices

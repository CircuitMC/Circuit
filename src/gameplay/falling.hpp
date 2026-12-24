// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>

namespace circuit::gameplay::detail {
// The dragon egg falls as sand does in the live rules, five ticks after a
// change instead of two (egg_falls, gravity_unload).
bool dragon_egg(BlockState s);
}

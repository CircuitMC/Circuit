// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>

namespace circuit::gameplay::bell {

// The mount determines which faces of the body can be struck.
[[nodiscard]] bool present(BlockState);
[[nodiscard]] bool rising(BlockState previous, BlockState current);
[[nodiscard]] bool strikeable(BlockState, contracts::Direction face, double height);

} // namespace circuit::gameplay::bell

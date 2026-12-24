// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/block.hpp>

namespace circuit::gameplay::scaffold {
[[nodiscard]] bool present(BlockState);
[[nodiscard]] constexpr contracts::Direction extension(const contracts::PlayerUse& use) noexcept {
    using contracts::Direction;
    if (use.sneaking) return use.scaffold_inside ? contracts::opposite(use.face) : use.face;
    return use.face == Direction::up ? use.horizontal : Direction::up;
}
} // namespace circuit::gameplay::scaffold

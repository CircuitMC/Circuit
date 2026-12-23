// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <span>

namespace circuit::view {

[[nodiscard]] std::optional<protocol::nbt::Tag> campfire_data(std::span<const contracts::ItemStack> slots,
    const server::Wire& wire, const gameplay::BlockEntity* full = nullptr, contracts::BlockPos pos = {});

} // namespace circuit::view

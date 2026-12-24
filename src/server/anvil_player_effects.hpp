// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/server/anvil.hpp>

namespace circuit::server::anvil::players {
[[nodiscard]] std::expected<void, std::string> read_effects(
    gameplay::LivingState&, const protocol::nbt::Tag&, const contracts::VersionBundle&);
void write_effects(const gameplay::PlayerInventory&, protocol::nbt::Tag&, const contracts::VersionBundle&);
} // namespace circuit::server::anvil::players

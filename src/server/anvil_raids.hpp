// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/raid_state.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::anvil::raid_data {
[[nodiscard]] std::optional<gameplay::RaidLevel> read(const protocol::nbt::Tag&, bool modern);
[[nodiscard]] protocol::nbt::Tag write(const gameplay::RaidLevel&, bool modern);
} // namespace circuit::server::anvil::raid_data

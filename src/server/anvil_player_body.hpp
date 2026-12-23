// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/server/anvil.hpp>

namespace circuit::server::anvil::players {

// These two projections exclude items and the two progress records.
// The caller must handle those before accepting the player.
[[nodiscard]] std::expected<gameplay::PlayerInventory, std::string>
read_body(const protocol::nbt::Tag&, const contracts::VersionBundle&,
          std::optional<contracts::PlayerKey> local = {});
[[nodiscard]] std::expected<protocol::nbt::Tag, std::string>
write_body(const gameplay::PlayerInventory&, const contracts::VersionBundle&, bool embedded = false);

} // namespace circuit::server::anvil::players

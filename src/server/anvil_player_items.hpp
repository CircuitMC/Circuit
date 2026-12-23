// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/server/anvil.hpp>
#include <functional>

namespace circuit::server::anvil::players {

// Borrow the world's Content and its release-specific item registry.
// Player inventories always use normal stack limits, including children.
struct Items {
    std::function<std::expected<contracts::ItemStack, std::string>(const protocol::nbt::Tag&)> load;
    std::function<std::expected<protocol::nbt::Tag, std::string>(const contracts::ItemStack&)> save;
};

[[nodiscard]] std::expected<void, std::string>
read_inventory(gameplay::PlayerInventory&, const protocol::nbt::Tag&, const contracts::VersionBundle&, const Items&);
[[nodiscard]] std::expected<void, std::string>
write_inventory(const gameplay::PlayerInventory&, protocol::nbt::Tag&, const contracts::VersionBundle&, const Items&);

} // namespace circuit::server::anvil::players

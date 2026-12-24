// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/server/anvil.hpp>
#include <string_view>

namespace circuit::server::anvil::players {

struct Progress {
    protocol::nbt::Tag recipes;
    std::string advancements;
};

[[nodiscard]] std::expected<void, std::string>
read_progress(gameplay::PlayerInventory&, const protocol::nbt::Tag* recipes, std::optional<std::string_view> advancements,
              const contracts::VersionBundle&, const PlayerFiles&);
[[nodiscard]] std::expected<Progress, std::string>
write_progress(const gameplay::PlayerInventory&, const contracts::VersionBundle&, const PlayerFiles&);

} // namespace circuit::server::anvil::players

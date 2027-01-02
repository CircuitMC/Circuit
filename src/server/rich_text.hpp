// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/bossbar.hpp>
#include <circuit/protocol/nbt.hpp>
#include <optional>
#include <string>

namespace circuit::server::rich {
using protocol::nbt::Tag;

// A component in its network form as the text form of NBT, and as the JSON that 1.21.4 stores.
[[nodiscard]] std::string snbt(const Tag&);
[[nodiscard]] std::string json(const Tag&);

// Names of teams, objectives and bars that are more than one styled text keep the whole component as text.
[[nodiscard]] std::optional<contracts::BossTitle> title(const Tag&);
[[nodiscard]] Tag component(const contracts::BossTitle&);
} // namespace circuit::server::rich

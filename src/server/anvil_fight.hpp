// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/end_fight.hpp>
#include <circuit/protocol/nbt.hpp>
#include <expected>

namespace circuit::server::anvil {
std::expected<std::optional<gameplay::EndFight>, std::string>
read_end_fight(const protocol::nbt::Tag& tag, std::uint64_t seed);
protocol::nbt::Tag save_end_fight(const std::optional<gameplay::EndFight>& fight, bool modern);
} // namespace circuit::server::anvil

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <optional>

namespace circuit::server::instrument_argument {

bool accepts(std::string_view key);
float cooldown_seconds(std::uint16_t item);
bool has_default(std::uint16_t item, std::string_view key, std::int32_t protocol);
bool matches_cooldown(std::uint16_t item, std::span<const std::byte> bytes);
std::optional<protocol::nbt::Tag> normalize(std::string_view key, const protocol::nbt::Tag& raw);

} // namespace circuit::server::instrument_argument

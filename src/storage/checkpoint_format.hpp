// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

namespace circuit::storage::detail {

constexpr std::int32_t legacy_format = 53;
constexpr std::int32_t identity_format = 54;
constexpr std::int32_t player_format = 55;

// Inspect only the magic and version. Never use this as an integrity check.
std::int32_t checkpoint_format(std::span<const std::byte> bytes);

} // namespace circuit::storage::detail

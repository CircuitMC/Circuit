// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

namespace circuit::storage::detail {

constexpr std::int32_t legacy_format = 53;
constexpr std::int32_t identity_format = 54;
constexpr std::int32_t player_format = 55;
constexpr std::int32_t rotation_format = 56;

// Format 56 extends exactly one base layout. Old version gates always use
// the base. Migration proofs must match the outer version on disk.
struct CheckpointFormat {
    std::int32_t base{};
    bool rotations{};
    [[nodiscard]] std::int32_t wire() const { return rotations ? rotation_format : base; }
    [[nodiscard]] bool valid() const { return base >= (rotations ? legacy_format : 1) && base <= player_format; }
};

// Inspect only the magic and version. Never use this as an integrity check.
CheckpointFormat checkpoint_format(std::span<const std::byte> bytes);

} // namespace circuit::storage::detail

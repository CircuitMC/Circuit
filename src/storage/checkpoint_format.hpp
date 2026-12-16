// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

namespace circuit::storage::detail {

constexpr std::int32_t first_sequence_format = 24;
constexpr std::int32_t legacy_format = 53;
constexpr std::int32_t identity_format = 54;
constexpr std::int32_t player_format = 55;
constexpr std::int32_t rotation_format = 56;
constexpr std::int32_t sparse_sequence_format = 57;

// Version gates use the base beneath any sparse sequence and rotation markers.
// Migration proofs must match the outermost version.
struct CheckpointFormat {
    std::int32_t base{};
    bool rotations{};
    bool sparse_sequences{};
    [[nodiscard]] bool extended() const { return rotations || sparse_sequences; }
    [[nodiscard]] std::int32_t wire() const {
        if (sparse_sequences) return sparse_sequence_format;
        return rotations ? rotation_format : base;
    }
    [[nodiscard]] bool valid() const { return base >= (extended() ? legacy_format : 1) && base <= player_format; }
};

// Inspect only the magic and version. Never use this as an integrity check.
CheckpointFormat checkpoint_format(std::span<const std::byte> bytes);

} // namespace circuit::storage::detail

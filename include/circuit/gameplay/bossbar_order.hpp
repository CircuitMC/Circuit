// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace circuit::gameplay {

// The display order indexes the canonical, strictly increasing key sequence.
// Equal buckets retain insertion order. Removing keys does not shrink the
// table, including when the last bar disappears.
struct BossOrder {
    using Keys = std::span<const std::string_view>;
    std::uint8_t bucket_bits{4};
    std::vector<std::uint8_t> ranks;
    bool operator==(const BossOrder&) const = default;

    [[nodiscard]] bool valid(Keys keys) const noexcept;
    // Deterministic fallback for images that never recorded tie order.
    [[nodiscard]] static std::optional<BossOrder> canonical(Keys keys);
    // Both transitions take the keys from before the mutation.
    [[nodiscard]] std::optional<BossOrder> inserted(Keys keys, std::string_view id) const;
    [[nodiscard]] std::optional<BossOrder> removed(Keys keys, std::string_view id) const;
};

} // namespace circuit::gameplay

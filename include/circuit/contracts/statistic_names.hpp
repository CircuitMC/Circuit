// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <span>
#include <string_view>

namespace circuit::contracts {

enum class StatisticKind : std::uint8_t {
    mined, crafted, used, broken, picked_up, dropped, killed, killed_by, custom
};

struct StatisticNames {
    std::span<const std::string_view> kinds{}, custom{};
};

// Each index is a protocol ID. Unknown protocols have no table.
[[nodiscard]] StatisticNames statistic_names(std::int32_t protocol) noexcept;

} // namespace circuit::contracts

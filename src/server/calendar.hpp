// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace circuit::server {

// Both local commands and functions resolve relative time against the
// changes preceding them in the input. Queries do not reserve admissions.
struct CalendarResult {
    std::variant<std::monostate, contracts::SetDayTime, contracts::SetWeather> change;
    std::int32_t answer{};
};

struct Calendar {
    enum Kind { set, add, daytime, gametime, day, weather } kind;
    std::int32_t ticks{};
    contracts::WeatherKind sky{};
    [[nodiscard]] std::optional<CalendarResult> resolve(std::uint64_t age, std::int64_t current) const;
};

struct CalendarError {
    std::string_view key;
    std::size_t cursor{};
    std::string_view number{};
    std::int32_t minimum{}, ticks{};
};

// The minimum applies after converting a decimal tick, second or day
// count to whole ticks. On failure, diagnostics refer to the input text.
std::expected<int, CalendarError> parse_duration(std::string_view text, int minimum, std::size_t cursor);

// Preserve empty words here. The local error cursor counts the original
// separators. A diagnostic retains views only until the caller formats it.
std::expected<Calendar, CalendarError> parse_calendar(std::span<const std::string_view> args);

} // namespace circuit::server

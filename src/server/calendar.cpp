// SPDX-License-Identifier: AGPL-3.0-only
#include "calendar.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

namespace circuit::server {
namespace {
std::expected<int, CalendarError> duration(std::string_view text, int minimum, std::size_t cursor) {
    const auto number = text.substr(0, text.find_first_not_of("0123456789.-"));
    if (number.empty()) return std::unexpected(CalendarError{"parsing.float.expected", cursor});
    float value{};
    const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (end != number.data() + number.size() || (ec != std::errc{} && ec != std::errc::result_out_of_range))
        return std::unexpected(CalendarError{"parsing.float.invalid", cursor, number});
    if (ec == std::errc::result_out_of_range) {
        // The validated decimal has no exponent. An out-of-range value
        // with zero integer part underflows. All others saturate below.
        const auto whole = number.substr(0, number.find('.'));
        if (whole.find_first_not_of("-0") != std::string_view::npos)
            value = number.front() == '-' ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
    }
    text.remove_prefix(number.size());
    const auto unit = text.substr(0, text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.+"));
    cursor += number.size() + unit.size();
    int scale = 1; // Both commands default to ticks.
    if (unit == "d") scale = 24000;
    else if (unit == "s") scale = 20;
    else if (!unit.empty() && unit != "t") return std::unexpected(CalendarError{"argument.time.invalid_unit", cursor});

    // Round the single-precision product with ties toward positive infinity.
    const float product = value * static_cast<float>(scale);
    const auto rounded = std::floor(static_cast<double>(product) + 0.5);
    const auto ticks = static_cast<int>(std::clamp<double>(rounded, INT32_MIN, INT32_MAX));
    if (ticks < minimum)
        return std::unexpected(CalendarError{"argument.time.tick_count_too_low", cursor, {}, minimum, ticks});
    if (unit.size() != text.size()) return std::unexpected(CalendarError{"command.expected.separator", cursor});
    return ticks;
}
} // namespace

std::expected<Calendar, CalendarError> parse_calendar(std::span<const std::string_view> args) {
    if (args.empty() || (args[0] != "time" && args[0] != "weather"))
        return std::unexpected(CalendarError{"command.unknown.command"});
    auto cursor = args[0].size();
    const auto missing = [&](std::size_t i) -> std::optional<CalendarError> {
        if (i == args.size()) return CalendarError{"command.unknown.command", cursor};
        if (i + 1 == args.size() && args[i].empty()) return CalendarError{"command.unknown.argument", cursor};
        ++cursor;
        return {};
    };
    if (auto error = missing(1)) return std::unexpected(*error);
    const auto action = args[1];
    Calendar result{Calendar::set};
    if (args[0] == "weather") {
        result.kind = Calendar::weather;
        if (action == "clear") result.sky = contracts::WeatherKind::clear;
        else if (action == "rain") result.sky = contracts::WeatherKind::rain;
        else if (action == "thunder") result.sky = contracts::WeatherKind::thunder;
        else return std::unexpected(CalendarError{"command.unknown.argument", cursor});
        if (args.size() == 2) return result;
    } else if (action != "set" && action != "add" && action != "query") {
        return std::unexpected(CalendarError{"command.unknown.argument", cursor});
    }
    cursor += action.size();
    if (auto error = missing(2)) return std::unexpected(*error);
    const auto arg = args[2];
    if (action == "query") {
        if (arg == "gametime") result.kind = Calendar::gametime;
        else if (arg == "daytime") result.kind = Calendar::daytime;
        else if (arg == "day") result.kind = Calendar::day;
        else return std::unexpected(CalendarError{"command.unknown.argument", cursor});
    } else if (action == "set" && arg == "day") result.ticks = 1000;
    else if (action == "set" && arg == "noon") result.ticks = 6000;
    else if (action == "set" && arg == "night") result.ticks = 13000;
    else if (action == "set" && arg == "midnight") result.ticks = 18000;
    else {
        const auto parsed = duration(arg, result.kind == Calendar::weather ? 1 : 0, cursor);
        if (!parsed) return std::unexpected(parsed.error());
        result.ticks = *parsed;
        if (action == "add") result.kind = Calendar::add;
    }
    if (args.size() > 3) {
        cursor += arg.size();
        if (args.size() > 4 || !args[3].empty()) ++cursor;
        return std::unexpected(CalendarError{"command.unknown.argument", cursor});
    }
    return result;
}

std::optional<CalendarResult> Calendar::resolve(std::uint64_t age, std::int64_t current) const {
    switch (kind) {
    case weather: return CalendarResult{contracts::SetWeather{sky, ticks}};
    case gametime: return CalendarResult{{}, static_cast<int>(age % INT32_MAX)};
    case day: return CalendarResult{{}, static_cast<int>(current / 24000 % INT32_MAX)};
    case daytime: return CalendarResult{{}, static_cast<int>(current % 24000)};
    case set: return CalendarResult{contracts::SetDayTime{ticks}, ticks};
    case add:
        if (current >= INT64_MAX - ticks) return {};
        return CalendarResult{contracts::SetDayTime{current + ticks}, static_cast<int>((current + ticks) % 24000)};
    }
    return {};
}

} // namespace circuit::server

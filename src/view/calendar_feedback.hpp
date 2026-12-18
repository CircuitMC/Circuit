// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_feedback.hpp"
#include "../server/calendar.hpp"

namespace circuit::view::command_feedback {
// Numeric translation arguments changed from an int array to a list of
// int tags between these two releases, even for a single query result.
inline Tag numbered(std::string key, std::initializer_list<std::int32_t> values, bool modern) {
    auto args = Tag::list(TagType::int_);
    if (modern) {
        for (const auto value : values) args.push(Tag::int_(value));
    } else args = Tag::int_array(std::vector<std::int32_t>(values));
    auto message = translated(std::move(key));
    message.set("with", std::move(args));
    return message;
}

inline Tag calendar_error(const server::CalendarError& error, bool modern) {
    if (error.key == "argument.time.tick_count_too_low")
        return numbered(std::string(error.key), {error.minimum, error.ticks}, modern);
    if (!error.number.empty()) return translated(std::string(error.key), strings({error.number}));
    return translated(std::string(error.key));
}

inline Tag calendar_reply(const server::CalendarResult& result, bool modern) {
    if (const auto* change = std::get_if<contracts::SetWeather>(&result.change)) {
        using contracts::WeatherKind;
        const auto name = change->kind == WeatherKind::clear ? "clear" : change->kind == WeatherKind::rain ? "rain" : "thunder";
        return translated(std::string("commands.weather.set.") + name);
    }
    const bool set = std::holds_alternative<contracts::SetDayTime>(result.change);
    return numbered(set ? "commands.time.set" : "commands.time.query", {result.answer}, modern);
}
} // namespace circuit::view::command_feedback

// SPDX-License-Identifier: AGPL-3.0-only
#include "command_reader.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>

namespace circuit::server {
namespace {
constexpr bool number_character(char c) { return (c >= '0' && c <= '9') || c == '.' || c == '-'; }
} // namespace

void CommandReader::fail(std::string key, std::vector<CommandArgument> arguments, std::optional<std::size_t> cursor) {
    if (!failure_) failure_ = CommandFailure{std::move(key), std::move(arguments), cursor.value_or(at_)};
}

void CommandReader::refuse(std::string key, std::vector<CommandArgument> arguments) {
    if (!failure_) failure_ = CommandFailure{std::move(key), std::move(arguments), {}};
}

bool CommandReader::more() {
    if (failure_ || at_ >= text_.size()) return false;
    if (text_[at_] != ' ') {
        fail("command.expected.separator");
        return false;
    }
    // A single trailing space is not an empty argument.
    if (at_ + 1 == text_.size()) {
        fail("command.unknown.argument");
        return false;
    }
    ++at_;
    return true;
}

void CommandReader::need() {
    if (!more()) fail("command.unknown.command");
}

void CommandReader::finish() {
    if (more()) fail("command.unknown.argument");
}

std::string_view CommandReader::peek() const {
    const auto end = std::min(text_.find(' ', at_), text_.size());
    return text_.substr(at_, end - at_);
}

std::size_t CommandReader::literal(std::initializer_list<std::string_view> names) {
    if (failure_) return names.size();
    const auto found = std::ranges::find(names, peek());
    if (found == names.end()) fail("command.unknown.argument");
    else at_ += found->size();
    return static_cast<std::size_t>(found - names.begin());
}

std::string_view CommandReader::token() {
    if (failure_) return {};
    const auto result = peek();
    at_ += result.size();
    return result;
}

std::string_view CommandReader::word() {
    if (failure_) return {};
    const auto start = at_;
    while (at_ < text_.size() && word_character(text_[at_])) ++at_;
    return text_.substr(start, at_ - start);
}

std::string_view CommandReader::compound() {
    if (failure_) return {};
    const auto start = at_;
    int depth{};
    char quote{};
    for (; at_ < text_.size(); ++at_) {
        const auto c = text_[at_];
        if (quote) {
            if (c == '\\') ++at_;
            else if (c == quote) quote = 0;
        } else if (depth && (c == '"' || c == '\'')) quote = c;
        else if (c == '[' || c == '{') ++depth;
        else if (c == ']' || c == '}') {
            if (depth) --depth;
        } else if (c == ' ' && !depth) break;
    }
    at_ = std::min(at_, text_.size());
    return text_.substr(start, at_ - start);
}

std::string_view CommandReader::target() {
    if (failure_ || at_ >= text_.size()) return {};
    return text_[at_] == '@' ? compound() : token();
}

std::optional<std::string> CommandReader::identifier() {
    if (failure_) return {};
    const auto start = at_;
    while (at_ < text_.size() && identifier_character(text_[at_])) ++at_;
    auto id = text_.substr(start, at_ - start);
    const auto split = id.find(':');
    const auto path = split == std::string_view::npos ? id : id.substr(split + 1);
    const auto space = split == std::string_view::npos ? std::string_view{} : id.substr(0, split);
    if (path.contains(':') || space.contains('/')) {
        at_ = start;
        fail("argument.id.invalid");
        return {};
    }
    return (space.empty() ? "minecraft" : std::string(space)) + ":" + std::string(path);
}

std::string_view CommandReader::number(bool) {
    const auto start = at_;
    while (at_ < text_.size() && number_character(text_[at_])) ++at_;
    return text_.substr(start, at_ - start);
}

std::optional<std::int32_t> CommandReader::integer(std::int32_t low, std::int32_t high) {
    if (failure_) return {};
    const auto start = at_;
    const auto digits = number(false);
    if (digits.empty()) {
        fail("parsing.int.expected");
        return {};
    }
    std::int32_t value{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (error != std::errc{} || end != digits.data() + digits.size()) fail("parsing.int.invalid", {std::string(digits)}, start);
    else if (value < low) fail("argument.integer.low", {low, value}, start);
    else if (value > high) fail("argument.integer.big", {high, value}, start);
    if (failure_) return {};
    return value;
}

std::optional<float> CommandReader::decimal(float low, float high) {
    if (failure_) return {};
    const auto start = at_;
    const auto digits = number(true);
    if (digits.empty()) {
        fail("parsing.float.expected");
        return {};
    }
    float value{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (error == std::errc::result_out_of_range) value = 0;
    else if (error != std::errc{} || end != digits.data() + digits.size()) fail("parsing.float.invalid", {std::string(digits)}, start);
    if (!failure_ && value < low) fail("argument.float.low", {low, value}, start);
    if (!failure_ && value > high) fail("argument.float.big", {high, value}, start);
    if (failure_) return {};
    return value;
}

std::optional<double> CommandReader::real() {
    if (failure_) return {};
    const auto start = at_;
    const auto digits = number(true);
    double value{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value, std::chars_format::fixed);
    if (digits.empty()) fail("parsing.double.expected");
    else if (error != std::errc{} || end != digits.data() + digits.size() || !std::isfinite(value))
        fail("parsing.double.invalid", {std::string(digits)}, start);
    if (failure_) return {};
    return value;
}

std::optional<bool> CommandReader::boolean() {
    if (failure_) return {};
    const auto start = at_;
    const auto value = word();
    if (value == "true" || value == "false") return value == "true";
    if (value.empty()) fail("parsing.bool.expected", {}, start);
    else fail("parsing.bool.invalid", {std::string(value)}, start);
    return {};
}

std::optional<std::int32_t> CommandReader::time(std::int32_t low) {
    if (failure_) return {};
    const auto start = at_;
    const auto digits = number(true);
    float value{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (digits.empty()) fail("parsing.float.expected");
    else if (error != std::errc{} || end != digits.data() + digits.size()) fail("parsing.float.invalid", {std::string(digits)}, start);
    const auto unit = word();
    if (failure_) return {};
    const auto scale = unit.empty() || unit == "t" ? 1 : unit == "s" ? 20 : unit == "d" ? 24000 : 0;
    if (!scale) {
        fail("argument.time.invalid_unit");
        return {};
    }
    const auto ticks = std::floor(static_cast<double>(value * static_cast<float>(scale)) + .5);
    const auto result = static_cast<std::int32_t>(std::clamp(ticks, double(INT32_MIN), double(INT32_MAX)));
    if (result < low) {
        fail("argument.time.tick_count_too_low", {low, result});
        return {};
    }
    return result;
}

std::optional<CommandReader::Range> CommandReader::range() {
    if (failure_) return {};
    const auto start = at_;
    const auto part = [&](std::optional<std::int32_t>& value) {
        const auto first = at_;
        while (at_ < text_.size() && number_character(text_[at_]) && !text_.substr(at_).starts_with("..")) ++at_;
        const auto digits = text_.substr(first, at_ - first);
        if (digits.empty()) return;
        std::int32_t number{};
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), number);
        if (error != std::errc{} || end != digits.data() + digits.size()) fail("parsing.int.invalid", {std::string(digits)}, start);
        else value = number;
    };
    Range result;
    part(result.low);
    if (ok() && text_.substr(at_).starts_with("..")) {
        at_ += 2;
        part(result.high);
    } else result.high = result.low;
    if (failure_) return {};
    if (!result.low && !result.high) fail("argument.range.empty", {}, start);
    else if (result.low && result.high && *result.low > *result.high) fail("argument.range.swapped", {}, start);
    if (failure_) return {};
    return result;
}
} // namespace circuit::server

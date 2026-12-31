// SPDX-License-Identifier: AGPL-3.0-only
#include "console.hpp"
#include <algorithm>
#include "../src/server/access_command.hpp"
#include <cerrno>
#include <charconv>
#include <cmath>
#include <limits>
#include <poll.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace circuit::app {
namespace {
std::string_view token(std::string_view& rest) {
    const auto start = rest.find_first_not_of(" \t");
    if (start == rest.npos) {
        rest = {};
        return {};
    }
    rest.remove_prefix(start);
    const auto word = rest.substr(0, rest.find_first_of(" \t"));
    rest.remove_prefix(word.size());
    return word;
}


std::optional<float> decimal(std::string_view text) {
    // The console grammar permits decimal fractions, including .5 and 1.,
    // but no leading plus, exponent, nonfinite spellings or locale digits.
    if (text.empty() || text.find_first_not_of("0123456789.") != text.npos) return {};
    float value{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value, std::chars_format::fixed);
    if (parsed.ptr != end) return {};
    if (parsed.ec == std::errc::result_out_of_range) {
        // With no exponent the integer part distinguishes overflow and
        // underflow. Let the caller apply its own range or saturation rule.
        const auto whole = text.substr(0, text.find('.'));
        return whole.find_first_not_of('0') == whole.npos ? 0.f : std::numeric_limits<float>::max();
    }
    if (parsed.ec != std::errc{}) return {};
    return value;
}

ConsoleCommand duration(ConsoleCommand::Kind kind, std::string_view text) {
    if (text.empty()) {
        if (kind == ConsoleCommand::step) return {kind, 1};
        return ConsoleCommand::invalid;
    }
    if (text == "stop")
        return kind == ConsoleCommand::step ? ConsoleCommand::cancel_step : ConsoleCommand::cancel_sprint;
    float scale = 1;
    if (text.ends_with('s')) scale = 20;
    if (text.ends_with('d')) scale = 24000;
    if (text.ends_with('t') || scale != 1) text.remove_suffix(1);
    const auto value = decimal(text);
    if (!value) return ConsoleCommand::invalid;
    // Scale at single precision, then round to the nearest positive tick.
    // Saturate before integer conversion, including a product of +infinity.
    const auto count = std::round(*value * scale);
    if (count < 1) return ConsoleCommand::invalid;
    if (count >= static_cast<float>(INT32_MAX)) return {kind, INT32_MAX};
    return {kind, static_cast<std::uint32_t>(count)};
}

} // namespace

std::optional<ConsoleCommand> Console::finish_line() {
    last_ = std::exchange(line_, {});
    if (std::exchange(overlong_, false)) return ConsoleCommand::too_long;
    return parse(last_);
}

std::optional<ConsoleCommand> Console::parse(std::string_view rest) {
    if (rest.ends_with('\r')) rest.remove_suffix(1);
    auto name = token(rest);
    if (name.empty()) return {};
    if (name.starts_with('/')) name.remove_prefix(1);
    const auto access = server::access::manages(name);
    if (access || name == "scoreboard" || name == "team" || name == "transfer") {
        if (name.size() + rest.size() > 1024) return ConsoleCommand::too_long;
        if (rest.find_first_of(std::string_view("\r\0", 2)) != rest.npos) return ConsoleCommand::invalid;
        ConsoleCommand command(access ? ConsoleCommand::admin :
                               name == "transfer" ? ConsoleCommand::transfer : ConsoleCommand::scoreboard);
        command.text.append(name).append(rest);
        return command;
    }
    const auto argument = token(rest);
    const auto value = token(rest);
    if (!token(rest).empty()) return ConsoleCommand::invalid;
    if (name == "tick") {
        if (argument == "step") return duration(ConsoleCommand::step, value);
        if (argument == "sprint") return duration(ConsoleCommand::sprint, value);
        if (argument == "rate") {
            const auto target = decimal(value);
            if (!target || *target < 1 || *target > 10000) return ConsoleCommand::invalid;
            return ConsoleCommand{ConsoleCommand::rate, 0, *target};
        }
        if (!value.empty()) return ConsoleCommand::invalid;
        if (argument == "query") return ConsoleCommand::query;
        if (argument == "freeze") return ConsoleCommand::freeze;
        if (argument == "unfreeze") return ConsoleCommand::unfreeze;
    }
    if (name == "time" && argument == "query" && value == "gametime") return ConsoleCommand::game_time;
    if (!value.empty()) return ConsoleCommand::invalid;
    if (name == "save-all" && (argument.empty() || argument == "flush")) return ConsoleCommand::save;
    if (name == "save-off" && argument.empty()) return ConsoleCommand::save_off;
    if (name == "save-on" && argument.empty()) return ConsoleCommand::save_on;
    if (name == "seed" && argument.empty()) return ConsoleCommand::seed;
    if (name == "stop" && argument.empty()) return ConsoleCommand::stop;
    return ConsoleCommand::invalid;
}

std::string Console::unread() const {
    auto text = deferred_ ? last_ + '\n' : std::string();
    // The rest of a line that is too long must not become a command.
    text += overlong_ ? std::string(bytes_.size() + 1, '?') : line_;
    text.append(bytes_.data() + pos_, end_ - pos_);
    text += inherited_;
    std::ranges::replace(text, '\0', '\1');
    return text;
}

std::optional<ConsoleCommand> Console::next(bool allow_read) {
    if (deferred_) return std::exchange(deferred_, std::nullopt);
    if (input_ < 0) return {};
    if (pos_ == end_ && !inherited_.empty()) {
        pos_ = 0;
        end_ = inherited_.copy(bytes_.data(), bytes_.size());
        inherited_.erase(0, end_);
    }
    if (pos_ == end_) {
        if (!allow_read) return {};
        pollfd fd{input_, POLLIN, 0};
        // Do not change the file status flags shared with the parent.
        const int ready = ::poll(&fd, 1, 0);
        if (ready == 0 || (ready < 0 && errno == EINTR)) return {};
        if (ready < 0 || !(fd.revents & (POLLIN | POLLHUP))) {
            input_ = -1;
            return ConsoleCommand::input_error;
        }
        const auto count = ::read(input_, bytes_.data(), bytes_.size());
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return {};
        if (count <= 0) {
            input_ = -1;
            if (count < 0) return ConsoleCommand::input_error;
            return finish_line();
        }
        pos_ = 0;
        end_ = static_cast<std::size_t>(count);
    }
    while (pos_ != end_) {
        const char c = bytes_[pos_++];
        if (c == '\n') {
            if (auto command = finish_line()) return command;
        } else if (!overlong_) {
            if (line_.size() == bytes_.size()) {
                line_.clear();
                overlong_ = true;
            } else {
                line_.push_back(c);
            }
        }
    }
    return {};
}

} // namespace circuit::app

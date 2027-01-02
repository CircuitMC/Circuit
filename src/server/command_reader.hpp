// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace circuit::server {

// A numeric argument keeps its type: the clients format each differently.
using CommandArgument = std::variant<std::int32_t, std::int64_t, float, std::string, double>;

// A translated failure. Without a cursor it has no second line.
struct CommandFailure {
    std::string key{};
    std::vector<CommandArgument> arguments{};
    std::optional<std::size_t> cursor{};
};

// Reads one command from left to right with the official argument rules and
// their diagnostics. Every reader leaves the cursor behind its argument.
// After the first failure all readers return nothing.
class CommandReader {
public:
    explicit CommandReader(std::string_view text, std::size_t at = 0) : text_(text), at_(at) {}

    [[nodiscard]] const std::optional<CommandFailure>& failure() const noexcept { return failure_; }
    [[nodiscard]] bool ok() const noexcept { return !failure_; }
    [[nodiscard]] std::size_t cursor() const noexcept { return at_; }
    [[nodiscard]] std::string_view text() const noexcept { return text_; }

    // Whether another argument follows. Something other than a separator
    // directly behind the last argument fails.
    bool more();
    // The command needs another argument here.
    void need();
    // No argument may follow.
    void finish();
    void fail(std::string key, std::vector<CommandArgument> arguments = {}, std::optional<std::size_t> cursor = {});
    // Fails without the line that shows the position.
    void refuse(std::string key, std::vector<CommandArgument> arguments = {});

    // Moves over characters the caller has inspected, or back over the
    // separator that more() consumed.
    void skip(std::size_t n) { if (!failure_) at_ += n; }
    void back() { if (!failure_) --at_; }
    // The next whole token, without moving past it.
    [[nodiscard]] std::string_view peek() const;
    // One of the literals, or a failure at the token.
    std::size_t literal(std::initializer_list<std::string_view> names);
    std::string_view token();      // up to the next space
    std::string_view target();     // a name or a selector with its brackets
    std::string_view word();       // unquoted string characters only
    std::string_view compound();   // a token whose brackets and quotes may hold spaces
    std::optional<std::string> identifier();
    std::optional<std::int32_t> integer(std::int32_t low = INT32_MIN, std::int32_t high = INT32_MAX);
    std::optional<float> decimal(float low, float high = std::numeric_limits<float>::max());
    std::optional<double> real();
    std::optional<bool> boolean();
    std::optional<std::int32_t> time(std::int32_t low = 0);
    struct Range {
        std::optional<std::int32_t> low, high;
    };
    std::optional<Range> range();

private:
    std::string_view number(bool fraction);
    std::string_view text_;
    std::size_t at_{};
    std::optional<CommandFailure> failure_{};
};

[[nodiscard]] constexpr bool word_character(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-' || c == '.' || c == '+';
}
[[nodiscard]] constexpr bool identifier_character(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '_' || c == '-' || c == '.' || c == '/' || c == ':';
}
} // namespace circuit::server

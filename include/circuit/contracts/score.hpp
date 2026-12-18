// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/text.hpp>
#include <algorithm>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

namespace circuit::contracts {

inline constexpr std::size_t max_score_name_bytes = 256;
inline constexpr std::size_t max_score_display_bytes = 1024;
inline constexpr std::size_t score_slot_count = 19;

[[nodiscard]] inline bool valid_score_objective(std::string_view name) noexcept {
    constexpr std::string_view chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-";
    return !name.empty() && name.size() <= max_score_name_bytes && name.find_first_not_of(chars) == name.npos;
}

[[nodiscard]] inline bool valid_score_holder(std::string_view name) noexcept {
    if (name.empty() || name.size() > max_score_name_bytes || name.starts_with('@') || name == "*") return false;
    return std::ranges::none_of(name, [](unsigned char c) { return c <= 0x20 || c == 0x7f; }) &&
           utf16_length(name).has_value();
}

[[nodiscard]] inline bool valid_score_display(std::string_view text) noexcept {
    return text.size() <= max_score_display_bytes && utf16_length(text).has_value();
}

enum class ScoreOperation : std::uint8_t { assign, add, subtract, multiply, divide, modulo, minimum, maximum, swap };

// Own both resolved names in a single allocation. Even two keys and an
// operator fit the command queue without widening its other alternatives.
class ScoreKey {
public:
    ScoreKey(std::string_view holder, std::string_view objective) : split_(holder.size()) {
        names_.reserve(holder.size() + objective.size());
        names_.append(holder).append(objective);
    }
    [[nodiscard]] std::string_view holder() const noexcept { return std::string_view(names_).substr(0, split_); }
    [[nodiscard]] std::string_view objective() const noexcept {
        return std::string_view(names_).substr(std::min(split_, names_.size()));
    }
    [[nodiscard]] bool valid() const noexcept {
        return valid_score_holder(holder()) && valid_score_objective(objective());
    }
    [[nodiscard]] std::strong_ordering operator<=>(const ScoreKey& other) const noexcept {
        if (const auto first = holder() <=> other.holder(); first != 0) return first;
        return objective() <=> other.objective();
    }
    bool operator==(const ScoreKey& other) const noexcept { return (*this <=> other) == 0; }

private:
    std::string names_;
    std::size_t split_;
};

// Only writes enter the simulation. Holder selection and default display
// text have already been resolved. The caller retains no borrowed names.
struct ScoreMutation {
    struct Create {
        std::string objective, display;
        bool operator==(const Create&) const = default;
    };
    struct Remove {
        std::string objective;
        bool operator==(const Remove&) const = default;
    };
    struct Rename {
        std::string objective, display;
        bool operator==(const Rename&) const = default;
    };
    struct Render {
        std::string objective;
        bool hearts{};
        bool operator==(const Render&) const = default;
    };
    struct Display {
        std::uint8_t slot{};
        std::optional<std::string> objective;
        bool operator==(const Display&) const = default;
    };
    struct Set {
        ScoreKey key;
        std::int32_t value{};
        bool operator==(const Set&) const = default;
    };
    struct Add {
        ScoreKey key;
        std::int32_t delta{};
        bool operator==(const Add&) const = default;
    };
    struct Reset {
        std::string holder;
        std::optional<std::string> objective;
        bool operator==(const Reset&) const = default;
    };
    struct Operate {
        ScoreKey target;
        ScoreOperation op;
        ScoreKey source;
        bool operator==(const Operate&) const = default;
    };
    std::variant<Create, Remove, Rename, Render, Display, Set, Add, Reset, Operate> write;
    bool operator==(const ScoreMutation&) const = default;

    // Shape only. Existence, budgets and arithmetic depend on earlier writes.
    [[nodiscard]] bool valid() const noexcept {
        if (write.valueless_by_exception()) return false;
        return std::visit([]<class T>(const T& data) {
            if constexpr (std::is_same_v<T, Create> || std::is_same_v<T, Rename>)
                return valid_score_objective(data.objective) && valid_score_display(data.display);
            else if constexpr (std::is_same_v<T, Remove> || std::is_same_v<T, Render>)
                return valid_score_objective(data.objective);
            else if constexpr (std::is_same_v<T, Display>)
                return data.slot < score_slot_count && (!data.objective || valid_score_objective(*data.objective));
            else if constexpr (std::is_same_v<T, Set> || std::is_same_v<T, Add>)
                return data.key.valid();
            else if constexpr (std::is_same_v<T, Reset>)
                return valid_score_holder(data.holder) && (!data.objective || valid_score_objective(*data.objective));
            else
                return data.target.valid() && data.op <= ScoreOperation::swap && data.source.valid();
        }, write);
    }
};
} // namespace circuit::contracts

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/text.hpp>
#include <circuit/contracts/bossbar.hpp>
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

// Team options use their wire values. Reset is the value just after
// the sixteen chat colors. Visibility and collision share the layout
// but have different names and different semantics for the last two.
inline constexpr std::string_view team_colors[]{"black", "dark_blue", "dark_green", "dark_aqua",
    "dark_red", "dark_purple", "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple",
    "yellow", "white", "reset"};
inline constexpr std::string_view team_visibility[]{"always", "never", "hideForOtherTeams", "hideForOwnTeam"};
inline constexpr std::string_view team_collision[]{"always", "never", "pushOtherTeams", "pushOwnTeam"};

struct TeamWrite {
    enum class Action : std::uint8_t {
        create, remove, join, leave, empty, display, color, friendly_fire, see_invisible,
        name_visibility, death_visibility, collision, prefix, suffix
    };
    Action action;
    std::string team{};
    std::string member{};
    BossTitle text{};
    std::uint8_t option{};
    bool operator==(const TeamWrite&) const = default;

    [[nodiscard]] bool valid() const noexcept {
        using enum Action;
        if (action > suffix || (action == leave ? !team.empty() : !valid_score_objective(team))) return false;
        if ((action == join || action == leave) ? !valid_score_holder(member) : !member.empty()) return false;
        if (action == create || action == display || action == prefix || action == suffix)
            return !option && text.valid();
        if (text != BossTitle{}) return false;
        if (action == color) return option < std::size(team_colors);
        if (action == friendly_fire || action == see_invisible) return option < 2;
        if (action == name_visibility || action == death_visibility || action == collision) return option < 4;
        return option == 0;
    }
};

// Criteria are persistent identifiers. Packet registry ordinals are local
// to a release and must never appear in replays or scoreboard images.
[[nodiscard]] inline bool valid_score_criterion(std::string_view name) noexcept {
    constexpr std::string_view builtin[]{"dummy", "trigger", "deathCount", "playerKillCount",
        "totalKillCount", "health", "food", "air", "armor", "xp", "level"};
    if (std::ranges::contains(builtin, name)) return true;
    for (std::string_view group : {"teamkill.", "killedByTeam."}) {
        if (!name.starts_with(group)) continue;
        const auto color = name.substr(group.size());
        return color != "reset" && std::ranges::contains(team_colors, color);
    }
    constexpr std::string_view groups[]{"minecraft.mined", "minecraft.crafted", "minecraft.used",
        "minecraft.broken", "minecraft.picked_up", "minecraft.dropped", "minecraft.killed",
        "minecraft.killed_by", "minecraft.custom"};
    const auto split = name.find(':');
    if (split == name.npos || !std::ranges::contains(groups, name.substr(0, split))) return false;
    const auto key = name.substr(split + 1);
    return key.starts_with("minecraft.") && key.size() > 10 && key.size() <= 128 &&
           key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_./-") == name.npos;
}

[[nodiscard]] inline bool readonly_score(std::string_view name) noexcept {
    return name == "health" || name == "food" || name == "air" || name == "armor" || name == "xp" || name == "level";
}

struct ScoreFormat {
    enum class Kind : std::uint8_t { inherited, blank, styled, fixed };
    Kind kind{};
    BossTitle value{};
    bool operator==(const ScoreFormat&) const = default;
    [[nodiscard]] bool valid() const noexcept {
        if (kind == Kind::fixed) return value.valid();
        if (kind == Kind::styled) return value.text.empty() && value.valid();
        return (kind == Kind::inherited || kind == Kind::blank) && value == BossTitle{};
    }
};

struct ScoreControl {
    enum class Action : std::uint8_t {
        enable, trigger, add, set, automatic, format, name, row_format, title
    };
    Action action{};
    std::string objective{}, holder{};
    std::int32_t number{};
    ScoreFormat format{};
    std::optional<BossTitle> display{};
    bool operator==(const ScoreControl&) const = default;

    [[nodiscard]] bool valid() const noexcept {
        const bool row = action <= Action::set || action == Action::name || action == Action::row_format;
        if (action > Action::title || !valid_score_objective(objective) ||
            (row ? !valid_score_holder(holder) : !holder.empty())) return false;
        if (action == Action::automatic ? (number != 0 && number != 1) :
            (action != Action::add && action != Action::set && number)) return false;
        if ((action == Action::format || action == Action::row_format) ? !format.valid() : format != ScoreFormat{})
            return false;
        if (display) return (action == Action::title || action == Action::name) && display->valid();
        return action != Action::title;
    }
};

// Only writes enter the simulation. Holder selection and default display
// text have already been resolved. The caller retains no borrowed names.
struct ScoreMutation {
    struct Create {
        std::string objective, display;
        std::string criterion{"dummy"};
        BossTitle style{}; // The display field owns the text.
        [[nodiscard]] bool extended() const noexcept { return criterion != "dummy" || style != BossTitle{}; }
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
    std::variant<Create, Remove, Rename, Render, Display, Set, Add, Reset, Operate, TeamWrite, ScoreControl> write{Create{}};
    bool operator==(const ScoreMutation&) const = default;

    // Shape only. Existence, budgets and arithmetic depend on earlier writes.
    [[nodiscard]] bool valid() const noexcept {
        if (write.valueless_by_exception()) return false;
        return std::visit([]<class T>(const T& data) {
            if constexpr (std::is_same_v<T, Create>)
                return valid_score_objective(data.objective) && valid_score_display(data.display) &&
                       valid_score_criterion(data.criterion) && data.style.text.empty() && data.style.valid();
            else if constexpr (std::is_same_v<T, Rename>)
                return valid_score_objective(data.objective) && valid_score_display(data.display);
            else if constexpr (std::is_same_v<T, Remove> || std::is_same_v<T, Render>)
                return valid_score_objective(data.objective);
            else if constexpr (std::is_same_v<T, Display>)
                return data.slot < score_slot_count && (!data.objective || valid_score_objective(*data.objective));
            else if constexpr (std::is_same_v<T, Set> || std::is_same_v<T, Add>)
                return data.key.valid();
            else if constexpr (std::is_same_v<T, Reset>)
                return valid_score_holder(data.holder) && (!data.objective || valid_score_objective(*data.objective));
            else if constexpr (std::is_same_v<T, TeamWrite> || std::is_same_v<T, ScoreControl>) return data.valid();
            else
                return data.target.valid() && data.op <= ScoreOperation::swap && data.source.valid();
        }, write);
    }
};
} // namespace circuit::contracts

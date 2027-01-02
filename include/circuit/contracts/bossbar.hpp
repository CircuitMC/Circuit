// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/text.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace circuit::contracts {

// Circuit resource limits, shared by admission, replay and image validation.
// They apply to complete values. Never truncate a name or a recipient set.
inline constexpr std::size_t max_boss_id_bytes = 256;
inline constexpr std::size_t max_boss_text_bytes = 1024;
inline constexpr std::size_t max_boss_players = 1024;

enum class BossColor : std::uint8_t { pink, blue, red, green, yellow, purple, white };
enum class BossOverlay : std::uint8_t { progress, notched_6, notched_10, notched_12, notched_20 };

[[nodiscard]] inline bool valid_boss_id(std::string_view id) noexcept {
    constexpr std::string_view alphabet = "abcdefghijklmnopqrstuvwxyz0123456789_.-";
    if (id.empty() || id.size() > max_boss_id_bytes) return false;
    const auto colon = id.find(':');
    return colon != 0 && colon != id.npos && colon + 1 < id.size() &&
           id.substr(0, colon).find_first_not_of(alphabet) == id.npos &&
           id.substr(colon + 1).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-/") == id.npos;
}

[[nodiscard]] inline bool valid_boss_players(const std::vector<PlayerKey>& players) noexcept {
    if (players.size() > max_boss_players) return false;
    PlayerKey last{};
    for (const auto key : players) {
        if (key <= last) return false;
        last = key;
    }
    return true;
}

// A literal may explicitly disable an inherited style. Store that separately
// from absence, without retaining input syntax or any protocol encoding.
struct BossTitle {
    std::string text;
    std::string color{};
    enum Style : std::uint8_t { bold = 1, italic = 2, underlined = 4, strikethrough = 8, obfuscated = 16 };
    std::uint8_t present{}, enabled{};
    // This color says that the text is a whole component in the text form of NBT, with parts, translations or events.
    static constexpr std::string_view whole = "component";
    bool operator==(const BossTitle&) const = default;

    [[nodiscard]] bool valid() const noexcept {
        if (text.size() > max_boss_text_bytes || !utf16_length(text) || present > 31 || (enabled & ~present))
            return false;
        if (color.empty()) return true;
        if (color == whole) return !present && !text.empty();
        if (color.size() > 12) return false;
        if (color.front() == '#')
            return color.size() == 7 && color.find_first_not_of("0123456789ABCDEF", 1) == color.npos;
        constexpr std::string_view colors[]{"black", "dark_blue", "dark_green", "dark_aqua", "dark_red",
            "dark_purple", "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"};
        return std::ranges::contains(colors, color);
    }
    // For a text that is kept apart from its style, as the scoreboard does.
    [[nodiscard]] bool styles(std::string_view other) const noexcept {
        return text.empty() && (color == whole ? !present && !other.empty() : valid());
    }
};

// Every write owns its normalized key and just the field being changed.
// Selector expansion and default namespaces are resolved before admission.
struct BossMutation {
    struct Create { BossTitle name; bool operator==(const Create&) const = default; };
    struct Remove { bool operator==(const Remove&) const = default; };
    struct Rename { BossTitle name; bool operator==(const Rename&) const = default; };
    struct Value { std::int32_t amount; bool operator==(const Value&) const = default; };
    struct Maximum { std::int32_t amount; bool operator==(const Maximum&) const = default; };
    struct Color { BossColor color; bool operator==(const Color&) const = default; };
    struct Overlay { BossOverlay overlay; bool operator==(const Overlay&) const = default; };
    struct Visible { bool visible; bool operator==(const Visible&) const = default; };
    struct Players { std::vector<PlayerKey> members; bool operator==(const Players&) const = default; };

    std::string id;
    std::variant<Create, Remove, Rename, Value, Maximum, Color, Overlay, Visible, Players> write;
    bool operator==(const BossMutation&) const = default;

    [[nodiscard]] bool valid() const noexcept {
        if (!valid_boss_id(id)) return false;
        if (const auto* add = std::get_if<Create>(&write)) return add->name.valid();
        if (const auto* rename = std::get_if<Rename>(&write)) return rename->name.valid();
        if (const auto* value = std::get_if<Value>(&write)) return value->amount >= 0;
        if (const auto* max = std::get_if<Maximum>(&write)) return max->amount > 0;
        if (const auto* color = std::get_if<Color>(&write)) return color->color <= BossColor::white;
        if (const auto* style = std::get_if<Overlay>(&write)) return style->overlay <= BossOverlay::notched_20;
        if (const auto* set = std::get_if<Players>(&write)) return valid_boss_players(set->members);
        return std::holds_alternative<Remove>(write) || std::holds_alternative<Visible>(write);
    }
};

} // namespace circuit::contracts

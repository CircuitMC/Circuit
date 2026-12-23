// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/text.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <array>
#include <memory>
#include <string>
#include <string_view>

namespace circuit::gameplay {

[[nodiscard]] inline bool sign_item(std::uint16_t item) noexcept {
    const auto* info = items::info(item);
    return info && info->name.ends_with("_sign");
}
[[nodiscard]] inline bool is_sign(BlockState state) noexcept {
    if (!state.is(BlockType::other)) return false;
    const auto type = registry::block_of(state.registry_state());
    return type && registry::game_name(*type).ends_with("_sign");
}
[[nodiscard]] inline bool hanging_sign(BlockState state) noexcept {
    return is_sign(state) && registry::game_name(*registry::block_of(state.registry_state())).ends_with("_hanging_sign");
}

// Formatting codes are stripped, including an upper-case code. A
// section sign followed by other text remains literal.
[[nodiscard]] inline std::string plain_sign_line(std::string_view line) {
    constexpr std::string_view codes = "0123456789abcdefklmnorABCDEFKLMNOR";
    std::string out;
    for (std::size_t i = 0; i < line.size();) {
        if (i + 2 < line.size() && line.substr(i, 2) == "\xc2\xa7" && codes.contains(line[i + 2])) i += 3;
        else out.push_back(line[i++]);
    }
    return out;
}

struct SignSide {
    std::array<std::string, 4> lines{};
    std::uint8_t color{15}; // The dye index of black.
    bool glowing{};

    [[nodiscard]] bool valid() const noexcept {
        if (color >= 16) return false;
        for (const auto& line : lines)
            if (!contracts::utf16_length(line, 384)) return false;
        return true;
    }
    bool operator==(const SignSide&) const = default;
};

struct SignText {
    SignSide front{}, back{};
    bool waxed{};
    bool hanging{};
    // A player editing the sign may submit either face once. Anvil
    // omits this lock. Native snapshots retain it for command replay.
    contracts::PlayerKey editor{};

    [[nodiscard]] bool valid() const noexcept {
        return front.valid() && back.valid() && (!waxed || editor == contracts::PlayerKey{});
    }
    bool operator==(const SignText&) const = default;
};

// Signed faces are sparse. Receipt copies keep their exact text even
// when another editor changes the sign in the same tick.
class SignRecord {
public:
    SignRecord() = default;
    explicit SignRecord(SignText text) : value_(std::make_shared<const SignText>(std::move(text))) {}
    explicit operator bool() const noexcept { return bool(value_); }
    const SignText& operator*() const noexcept { return *value_; }
    const SignText* operator->() const noexcept { return value_.get(); }
    bool operator==(const SignRecord& other) const noexcept {
        return value_ == other.value_ || (value_ && other.value_ && *value_ == *other.value_);
    }
private:
    std::shared_ptr<const SignText> value_;
};
} // namespace circuit::gameplay

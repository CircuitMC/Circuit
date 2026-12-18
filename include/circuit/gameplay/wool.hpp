// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <array>
#include <cstdint>
#include <optional>

namespace circuit::gameplay::wool {

// The low four bits of a sheep's coat use the same order as dye colors.
// Registry IDs are independent of that order.
inline constexpr std::array<std::uint16_t, 16> items_by_color{
    items::white_wool, items::orange_wool, items::magenta_wool, items::light_blue_wool,
    items::yellow_wool, items::lime_wool, items::pink_wool, items::gray_wool,
    items::light_gray_wool, items::cyan_wool, items::purple_wool, items::blue_wool,
    items::brown_wool, items::green_wool, items::red_wool, items::black_wool};
inline constexpr std::array<std::uint16_t, 16> dyes_by_color{
    items::white_dye, items::orange_dye, items::magenta_dye, items::light_blue_dye,
    items::yellow_dye, items::lime_dye, items::pink_dye, items::gray_dye,
    items::light_gray_dye, items::cyan_dye, items::purple_dye, items::blue_dye,
    items::brown_dye, items::green_dye, items::red_dye, items::black_dye};

[[nodiscard]] constexpr std::optional<std::uint8_t> dye_color(std::uint16_t item) noexcept {
    for (std::uint8_t i = 0; i < dyes_by_color.size(); ++i)
        if (item == dyes_by_color[i]) return i;
    return std::nullopt;
}

[[nodiscard]] inline bool one_piece(std::uint64_t packed) noexcept {
    const auto item = static_cast<std::uint16_t>(packed >> 8);
    for (const auto wool : items_by_color)
        if (item == wool) return packed == contracts::pack_stack({item, 1});
    return false;
}

} // namespace circuit::gameplay::wool

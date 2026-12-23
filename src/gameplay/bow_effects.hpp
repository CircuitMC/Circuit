// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>

namespace circuit::gameplay::detail {

struct BowEffects {
    bool infinity{}, flame{};
    std::uint8_t power{}, punch{};
};

[[nodiscard]] inline BowEffects bow_effects(const GameData* data, const ItemStack& held) {
    BowEffects result;
    if (!data || !data->enchantments_of || held.components.empty()) return result;
    for (const auto& [id, level] : data->enchantments_of(held.components, false)) {
        if (level <= 0) continue;
        const auto value = static_cast<std::uint8_t>(std::min(level, 255));
        if (id == data->bow.infinity) result.infinity = true;
        if (id == data->bow.flame) result.flame = true;
        if (id == data->bow.punch) result.punch = value;
        if (id == data->bow.power) result.power = value;
    }
    return result;
}

} // namespace circuit::gameplay::detail

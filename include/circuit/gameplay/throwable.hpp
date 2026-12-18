// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/item_ids.hpp>
#include <cstdint>

namespace circuit::gameplay {

constexpr bool egg_item(std::uint16_t item) noexcept {
    return item == items::egg || item == items::blue_egg || item == items::brown_egg;
}

constexpr bool throwable_egg(std::uint16_t item, int protocol) noexcept {
    return item == items::egg || (protocol == 772 && egg_item(item));
}

} // namespace circuit::gameplay

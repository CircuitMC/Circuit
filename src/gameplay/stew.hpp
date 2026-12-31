// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/items.hpp>
#include <utility>
#include <vector>

namespace circuit::gameplay::detail {
// Both a farmer's offer and a brown mooshroom's bowl carry one effect.
inline contracts::ItemStack suspicious_stew(int schema, std::uint8_t effect, std::uint32_t ticks) {
    std::vector<std::byte> bytes{std::byte{1}, std::byte(effect)};
    while (ticks > 127) {
        bytes.push_back(std::byte((ticks & 127) | 128));
        ticks >>= 7;
    }
    bytes.push_back(std::byte(ticks));
    const std::uint16_t type = schema == 769 ? 42 : 44;
    return {items::suspicious_stew, 1, 0, contracts::ComponentPatch::make(schema, {{type, std::move(bytes)}}, {}, {})};
}
} // namespace circuit::gameplay::detail

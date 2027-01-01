// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>
#include <array>
#include <optional>

namespace circuit::view {

// Open windows project their occupied slots every tick. Join the two
// immutable registries by name once per release, including missing items.
inline std::optional<std::int32_t> wire_item_number(const protocol::ContentTables& tables, std::uint16_t item) {
    if (!gameplay::items::valid(item)) return {};
    const auto index = [&] {
        std::array<std::optional<std::int32_t>, gameplay::items::max_id + 1> numbers{};
        for (std::uint16_t id = 1; id <= gameplay::items::max_id; ++id)
            numbers[id] = tables.item_id(gameplay::items::info(id)->name);
        return numbers;
    };
    if (tables.protocol() == 769) {
        static const auto early = index();
        return early[item];
    }
    static const auto late = index();
    return late[item];
}

} // namespace circuit::view

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/food.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::server::item_consumption {

[[nodiscard]] std::optional<protocol::Bytes> default_value(std::uint16_t item, std::string_view key, std::int32_t protocol);
[[nodiscard]] std::optional<protocol::nbt::Tag> argument(std::string_view key, const protocol::nbt::Tag&);
[[nodiscard]] std::optional<std::vector<gameplay::food::Action>> protection(const protocol::ComponentCodec&,
    const protocol::ComponentContext&, const contracts::ItemStack&);
[[nodiscard]] std::optional<gameplay::food::Use> resolve(const protocol::ComponentCodec&,
    const protocol::ComponentContext&, const contracts::ItemStack&);

} // namespace circuit::server::item_consumption

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/food.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::server::item_consumption {
[[nodiscard]] std::optional<float> number(const protocol::nbt::Tag&);
[[nodiscard]] std::optional<std::int32_t> integer(const protocol::nbt::Tag*);
// A potion command validates hidden levels but writes only the visible
// level. Explicit consumable actions retain their entire chains.
[[nodiscard]] std::optional<protocol::nbt::Tag> potion_level(const protocol::nbt::Tag&);
[[nodiscard]] std::optional<protocol::nbt::Tag> action_fields(const protocol::nbt::Tag&);
void add_defaults(protocol::nbt::Tag&, const gameplay::food::Consumable&);
[[nodiscard]] protocol::ComponentContext effect_names();
[[nodiscard]] bool project_actions(std::vector<gameplay::food::Action>&, const protocol::ComponentCodec&,
                                   const protocol::ComponentContext&, const contracts::ComponentPatch::Added&);
[[nodiscard]] bool matches(const protocol::ComponentCodec&, std::uint16_t, const protocol::Bytes&, const protocol::Bytes&);
} // namespace circuit::server::item_consumption

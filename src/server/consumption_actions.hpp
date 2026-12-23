// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/food.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::server::item_consumption {
[[nodiscard]] std::optional<float> number(const protocol::nbt::Tag&);
[[nodiscard]] std::optional<std::int32_t> integer(const protocol::nbt::Tag*);
[[nodiscard]] std::optional<protocol::nbt::Tag> action_fields(const protocol::nbt::Tag&);
void add_defaults(protocol::nbt::Tag&, const gameplay::food::Consumable&);
[[nodiscard]] protocol::ComponentContext effect_names();
[[nodiscard]] bool project_actions(gameplay::food::Use&, const protocol::ComponentCodec&,
                                   const protocol::ComponentContext&, const contracts::ComponentPatch::Added&);
[[nodiscard]] bool matches(const protocol::ComponentCodec&, const protocol::Bytes&, const protocol::Bytes&);
} // namespace circuit::server::item_consumption

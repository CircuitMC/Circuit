// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::server::item_metadata {

[[nodiscard]] bool text(std::string_view key);
[[nodiscard]] bool firework(std::string_view key);
[[nodiscard]] bool entity_data(std::string_view key);
[[nodiscard]] constexpr bool has_actions(std::string_view key) {
    return key == "consumable" || key == "death_protection";
}
[[nodiscard]] bool accepts(std::string_view key);
[[nodiscard]] bool has_default(std::uint16_t item, std::string_view key, std::int32_t protocol);
[[nodiscard]] std::optional<protocol::Bytes> default_value(std::uint16_t item, std::string_view key,
                                                            std::int32_t protocol);
[[nodiscard]] std::optional<protocol::Bytes> encode(const protocol::ComponentCodec&, std::uint16_t,
                                                    const protocol::nbt::Tag&, const protocol::ComponentContext&);

} // namespace circuit::server::item_metadata

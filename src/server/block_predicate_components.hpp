// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::server {

struct ItemFilter;
enum class PredicateForm { command, saved };

[[nodiscard]] constexpr bool block_predicate_key(std::string_view key) {
    return key == "can_place_on" || key == "can_break";
}
[[nodiscard]] bool valid_damage_match(const protocol::nbt::Tag&, PredicateForm);
[[nodiscard]] std::optional<protocol::Bytes> block_predicate_from_tag(
    const protocol::ComponentCodec&, std::uint16_t, const protocol::nbt::Tag&, const protocol::ComponentContext&,
    PredicateForm, ItemFilter* filter = nullptr);
[[nodiscard]] std::optional<protocol::nbt::Tag> block_predicate_to_tag(
    const protocol::ComponentCodec&, std::uint16_t, std::span<const std::byte>, const protocol::ComponentContext&);

} // namespace circuit::server

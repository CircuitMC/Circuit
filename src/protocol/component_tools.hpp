// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/nbt.hpp>
#include <optional>
#include <span>
#include <string_view>

// Save forms of the components that say what an item works on: lodestone
// compasses, tools, weapons, repair materials and enchantability. The shapes
// and omitted defaults are those of the worlds in tests/fixtures/anvil and of
// minecraft.wiki "Data component format".
namespace circuit::protocol::detail {

[[nodiscard]] bool tool_component(std::string_view key) noexcept;
[[nodiscard]] std::optional<nbt::Tag> save_tool(std::int32_t protocol, std::string_view key, std::span<const std::byte>);
[[nodiscard]] std::optional<Bytes> load_tool(std::int32_t protocol, std::string_view key, const nbt::Tag&);

} // namespace circuit::protocol::detail

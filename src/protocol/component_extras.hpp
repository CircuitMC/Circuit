// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

// Save forms of the components that 1.21.5 to 1.21.8 added: how an item
// blocks attacks, its breaking sound, the trim material it provides and the
// variants of the animals of a spawn egg. The shapes and omitted defaults
// are those /data shows on the official server.
namespace circuit::protocol::detail {

[[nodiscard]] bool extra_component(std::int32_t protocol, std::string_view key) noexcept;
[[nodiscard]] std::optional<nbt::Tag> save_extra(std::string_view key, std::span<const std::byte>, const ComponentContext&);
[[nodiscard]] std::optional<Bytes> load_extra(std::string_view key, const nbt::Tag&, const ComponentContext&);

// An armor trim whose material or pattern may stand in the component itself.
[[nodiscard]] std::optional<nbt::Tag> save_trim_part(Reader&, bool material, const ComponentContext&);
[[nodiscard]] bool load_trim_part(Writer&, const nbt::Tag&, bool material, const ComponentContext&);

} // namespace circuit::protocol::detail

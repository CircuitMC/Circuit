// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::protocol::detail {
std::optional<nbt::Tag> save_firework(std::int32_t protocol, std::string_view key, std::span<const std::byte>);
std::optional<Bytes> load_firework(std::int32_t protocol, std::string_view key, const nbt::Tag&);
} // namespace circuit::protocol::detail

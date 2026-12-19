// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::protocol::detail {
std::optional<nbt::Tag> save_block_state(std::span<const std::byte>);
std::optional<Bytes> load_block_state(const nbt::Tag&);
std::optional<nbt::Tag> save_bees(std::span<const std::byte>);
std::optional<Bytes> load_bees(const nbt::Tag&);
} // namespace circuit::protocol::detail

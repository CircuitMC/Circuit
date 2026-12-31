// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/command_reader.hpp"
#include "../server/entity_selector.hpp"
#include <circuit/protocol/nbt.hpp>
#include <functional>

namespace circuit::view {
using MessageNames = std::function<std::optional<std::vector<protocol::nbt::Tag>>(
    std::string_view, const server::selector::Selector&)>;

// The selector syntax and text budget are the same in chat and in a function.
[[nodiscard]] std::expected<std::optional<protocol::nbt::Tag>, server::CommandFailure>
expand_message(std::string_view text, std::size_t start, const protocol::ContentTables&, const MessageNames&);
} // namespace circuit::view

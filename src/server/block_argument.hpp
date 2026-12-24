// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_reader.hpp"
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt.hpp>
#include <optional>
#include <string>
#include <vector>

namespace circuit::data { class DataPacks; }

namespace circuit::server {
// A block with some of its properties, or a block tag where one may stand.
struct BlockArgument {
    bool tag{};
    std::string id;                                // of the block or the tag
    std::vector<std::string> blocks{};             // sorted
    std::vector<protocol::Property> properties{};  // only those written
    std::optional<protocol::nbt::Tag> data{};
};

// Reads like the official parser and fails with its diagnostics.
[[nodiscard]] std::optional<BlockArgument> read_block(CommandReader&, const protocol::ContentTables&,
                                                      const data::DataPacks*, bool tags);
} // namespace circuit::server

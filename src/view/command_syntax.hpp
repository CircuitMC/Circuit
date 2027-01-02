// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_help.hpp"
#include "../server/command_reader.hpp"
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <optional>
#include <string_view>

namespace circuit::data { class DataPacks; }

namespace circuit::view {

// What an argument can name.
struct SyntaxContext {
    const contracts::VersionBundle& bundle;
    const protocol::ContentTables& tables;
    const protocol::ComponentCodec* codec{protocol::ComponentCodec::for_protocol(bundle.protocol)};
    const data::DataPacks* packs{};
    const protocol::ComponentContext* components{};
};

// Reads a command along the declared tree, as the official dispatcher does, and explains where it stops being one.
// Nothing if the whole text is a command, or if an argument on the way is of a kind that this reader cannot judge.
[[nodiscard]] std::optional<server::CommandFailure> command_fault(const CommandHelp&, std::string_view text, const SyntaxContext&);

} // namespace circuit::view

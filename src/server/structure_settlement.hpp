// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_program.hpp"
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::jigsaw {

// Selection and collision use one immutable envelope. A list inherits
// sockets from its first part and applies all its parts in order.
struct SettlementSource;
struct SettlementRules;
std::optional<std::string_view> settlement_socket(const protocol::nbt::Tag&, TemplateConnector&);
std::shared_ptr<const gameplay::BlockEntity> settlement_interior(
    const contracts::VersionBundle&, const protocol::nbt::Tag&, gameplay::BlockState);
struct SettlementElement {
    struct Part {
        std::string location, processors;
        bool legacy{};
        std::shared_ptr<const SettlementSource> source;
        std::shared_ptr<const SettlementRules> rules;
    };
    std::vector<Part> parts;
    std::string feature;
    bool list{};
    static std::shared_ptr<const PreparedTemplate> frame(const contracts::VersionBundle&,
        contracts::BlockPos size, std::vector<TemplateConnector> connectors);
};
} // namespace circuit::server::jigsaw

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_material.hpp"
#include "structure_settlement.hpp"
#include <set>

namespace circuit::server::jigsaw {

struct SettlementSource {
    struct Cell {
        contracts::BlockPos offset;
        Material state;
        std::shared_ptr<const gameplay::BlockEntity> object;
        bool socket{};
    };
    struct Resident {
        contracts::Vec3 feet;
        protocol::nbt::Tag data;
        contracts::BlockPos marker;
        float yaw{};
    };
    contracts::BlockPos size;
    std::vector<TemplateConnector> sockets;
    std::vector<Cell> cells;
    std::vector<Resident> residents;
};
struct SettlementRules {
    struct Match {
        enum class Form { any, block, state, tag, random_block };
        Form form{};
        std::string block;
        std::uint32_t state{};
        std::set<std::string, std::less<>> tag;
        float chance{};
    };
    struct Range {
        int near{}, far{};
        float minimum{}, maximum{};
        char axis{};
    };
    struct Test {
        Match incoming, terrain;
        Material output;
        std::optional<Range> range{};
    };
    struct Processor {
        std::vector<Test> tests;
        std::optional<float> integrity;
        std::optional<Match> rottable{}, protected_terrain{};
    };
    std::vector<Processor> sequence;
};
std::shared_ptr<const SettlementSource> load_settlement(
    const contracts::VersionBundle&, const data::DataPacks&, const std::string& id, std::size_t& cells);
std::shared_ptr<const SettlementRules> settlement_rules(
    const contracts::VersionBundle&, const data::DataPacks&, const std::string& id, std::size_t& bytes);

} // namespace circuit::server::jigsaw

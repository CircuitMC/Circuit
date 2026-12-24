// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "settlement_data.hpp"

namespace circuit::server::jigsaw {

// The same source can occur in standard, abandoned and overlay entries.
// Cache only its validated geometry and keep each processor list on its
// own pool entry. Pool edges are resource names even when cyclic.
struct SettlementLibrary {
    std::map<std::string,std::shared_ptr<const SettlementSource>> sources;
    std::map<std::string,std::shared_ptr<const SettlementRules>> processors;
    std::set<std::string> features;
    std::set<std::string> pools;
};

bool settlement_profile(const StructureRegistry::Definition&, const data::DataPacks&);
Root settlement_root(const contracts::VersionBundle&, const data::DataPacks&, SettlementLibrary&,
                     const StructureRegistry::Definition&, Catalog&, unsigned ordinal, int& radius,
                     std::size_t& bytes, std::size_t& slots, std::size_t& cells, std::size_t& links);
} // namespace circuit::server::jigsaw

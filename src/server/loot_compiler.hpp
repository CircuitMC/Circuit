// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "registries.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/loot.hpp>
#include <cstddef>
#include <map>
#include <string>
#include <unordered_map>

namespace circuit::server {

// The general reward compiler also needs the block bonus parameters.
std::optional<gameplay::loot::Function> block_bonus(std::string_view formula, const auth::Json* parameters);

struct LootCompilation {
    // Per internal registry block: its loot table,
    // when it is in the supported subset (gameplay/loot.hpp).
    std::unordered_map<std::uint32_t, gameplay::loot::Table> tables;
    std::size_t blocks{};   // includes aliases such as wall torches
    std::map<std::string, std::size_t> refused; // why tables did not compile, by reason
    std::map<std::uint32_t, std::string> refusals_by_block;
};

// Compiles the block loot tables of `packs` (data/<ns>/loot_table/blocks/<block>.json)
// for the blocks in `bundle`'s release. Items must
// be in its item registry. Enchantment ids are those of `registries`; without
// an enchantment registry no tool has any.
LootCompilation compile_block_loot(const data::DataPacks& packs, const contracts::VersionBundle& bundle,
                                   const std::vector<RegistryEntries>& registries);

} // namespace circuit::server

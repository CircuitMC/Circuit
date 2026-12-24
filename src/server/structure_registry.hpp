// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <map>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/structure_layout.hpp>

namespace circuit::server {

// The placement pass resolves set membership and biome constraints.
// Piece builders must also validate the type-specific JSON they use.
struct StructureRegistry {
    struct Definition {
        std::string type, step, adaptation;
        std::vector<std::string> biomes;
        auth::Json body;
    };
    gameplay::StructureLayout::Handle layout;
    std::map<std::string, Definition, std::less<>> definitions;
};

// An absent override selects all sets. A present, empty span selects none.
// An unavailable definition in an explicitly selected set is an error.
std::expected<StructureRegistry, std::string> compile_structure_registry(
    const data::DataPacks& packs, std::uint64_t seed, contracts::DimensionId dimension,
    std::span<const std::string> possible_biomes, const gameplay::StructureLayout::BiomeAt& source,
    std::optional<std::span<const std::string>> overrides = {},
    const gameplay::StructureLayout::Rings& rings = {});

} // namespace circuit::server

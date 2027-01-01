// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>

namespace circuit::data {
// For a separately validated, plain operator directory only. Keep tag
// sources before expansion and template bytes before interpretation.
// In subset mode the terrain snapshot must account for every other file.
std::expected<std::map<std::string, std::string>, std::string> structure_sources(
    const contracts::VersionBundle&, const std::filesystem::path&, const PackInfo& expected, bool subset = false);

// Runtime access only. Read a single checked entry from the exact archive
// whose version and digest were verified while selecting this pack stack.
class StructureArchive {
public:
    [[nodiscard]] static std::expected<std::string, std::string> read(
        const DataPacks&, const contracts::VersionBundle&, std::string_view id);
    // Names from the same directory, without reading template contents.
    [[nodiscard]] static std::vector<std::string> names(const DataPacks&, const contracts::VersionBundle&);
    // True if the archive verified for this release has no such template.
    [[nodiscard]] static bool lacks(const DataPacks&, const contracts::VersionBundle&, std::string_view id);
};
} // namespace circuit::data

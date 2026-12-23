// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/server/anvil.hpp>

namespace circuit::server {
struct ServerData;

namespace anvil {
class WorldgenSource;

// The prepared experiment supplies the component tables. The metadata
// returned by a conversion alone cannot authorize another conversion.
std::expected<ImportResult, std::string> import_experimental_world(
    const std::filesystem::path& source, const contracts::VersionBundle& bundle,
    const ServerData& data, const ImportOptions& options = {}, const WorldgenSource* preset = nullptr);
std::expected<ExportReport, std::string> export_experimental_world(
    const gameplay::WorldDump& state, const contracts::VersionBundle& bundle,
    const std::filesystem::path& target, const ServerData& data, const ExportOptions& options = {}, const WorldgenSource* preset = nullptr);

} // namespace anvil
} // namespace circuit::server

// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "biome_source.hpp"
#include <circuit/server/anvil.hpp>

namespace circuit::server::anvil {

// A snapshot of one external, self-contained worldgen pack. Conversion
// writes only the selected JSON resources, never the operator's directory
// or the contents of an official game archive.
class WorldgenSource {
public:
    static std::expected<WorldgenSource, std::string> select(
        const contracts::VersionBundle& bundle, const data::PackOptions& options,
        const data::DataPacks& active, std::string_view preset,
        const gameplay::FlatLayers& trees = {}, gameplay::ClimateTies ties = gameplay::ClimateTies::column);

    [[nodiscard]] bool matches(const contracts::VersionBundle& bundle) const { return bundle.id == release_; }
    [[nodiscard]] const gameplay::FlatLayers& layers() const { return layers_; }
    [[nodiscard]] const std::optional<gameplay::FlatTree>& tree() const { return tree_; }
    [[nodiscard]] std::string entry() const { return "file/" + name_; }
    [[nodiscard]] protocol::nbt::Tag generator(std::uint64_t seed) const;
    [[nodiscard]] bool matches_generator(std::uint64_t seed, const protocol::nbt::Tag& saved) const;
    [[nodiscard]] std::expected<gameplay::BiomeField::Handle, std::string> biomes(
        const contracts::VersionBundle& bundle, std::uint64_t seed) const;
    [[nodiscard]] std::expected<void, std::string> check_pack(
        const contracts::VersionBundle& bundle, const std::filesystem::path& world) const;
    [[nodiscard]] std::expected<void, std::string> write_pack(const std::filesystem::path& world) const;

private:
    [[nodiscard]] protocol::nbt::Tag make_generator(std::uint64_t seed, bool explicit_scale) const;
    WorldgenSource() = default;
    std::int32_t min_y_{};
    gameplay::FlatLayers layers_;
    std::optional<gameplay::FlatTree> tree_;
    std::string release_, name_, settings_;
    std::string preset_;
    BiomeSource source_;
    gameplay::ClimateTies ties_{};
    std::shared_ptr<const data::DataPacks> climate_;
    std::map<std::string, std::string> files_;
};

protocol::nbt::Tag flat_generator(std::int32_t min_y, const ExportOptions& options, bool trees);

std::expected<ImportResult, std::string> import_pack_world(
    const std::filesystem::path& source, const contracts::VersionBundle& bundle, const WorldgenSource& preset,
    const ImportOptions& options = {});

std::expected<ExportReport, std::string> export_pack_world(
    const gameplay::WorldDump& state, const contracts::VersionBundle& bundle, const std::filesystem::path& target,
    const WorldgenSource& preset, const ExportOptions& options = {});

} // namespace circuit::server::anvil

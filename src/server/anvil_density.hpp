// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "biome_source.hpp"
#include <array>
#include <circuit/server/anvil.hpp>

namespace circuit::server::anvil {

// A snapshot of an external worldgen pack or a reference to the verified
// vanilla pack. Flat structures and fossil features can include binary
// templates from that directory. Export never embeds files from a jar.
// A profile identifies the generator. Import and export separately require
// biomes() to resolve every dimension and its complete generation rules.
class WorldgenSource {
public:
    static std::expected<WorldgenSource, std::string> select(
        const contracts::VersionBundle& bundle, const data::PackOptions& options,
        const data::DataPacks& active, std::string_view preset,
        const gameplay::FlatLayers& trees = {}, gameplay::ClimateTies ties = gameplay::ClimateTies::column);

    static std::expected<WorldgenSource, std::string> select_structures(
        const contracts::VersionBundle&, const data::PackOptions&, const data::DataPacks& active,
        const gameplay::FlatLayers&, std::string biome, const std::vector<std::string>& sets);
    [[nodiscard]] bool flat_structures() const noexcept { return !sets_.empty(); }
    [[nodiscard]] const std::string& flat_biome() const noexcept { return biome_; }
    [[nodiscard]] bool accepts_sets(const gameplay::StructureSettings& settings) const noexcept {
        return !flat_structures() || (!settings.inherit_flat && settings.flat_sets == sets_);
    }
    [[nodiscard]] bool vanilla() const noexcept { return name_.empty(); }
    [[nodiscard]] bool matches(const contracts::VersionBundle& bundle) const {
        return bundle.id == release_ && ((!vanilla() && !flat_structures()) ||
                                           (bundle.rules && bundle.rules->id == contracts::portal_rules));
    }
    [[nodiscard]] const gameplay::FlatLayers& layers() const { return layers_; }
    // Spatial generators may select the top two layers as spawn
    // surfaces. Their feet positions can be above the last block.
    [[nodiscard]] bool spatial() const noexcept { return spatial_; }
    [[nodiscard]] bool has_dimensions() const {
        return !profiles_[1].settings.empty() || !profiles_[2].settings.empty();
    }
    [[nodiscard]] const std::optional<gameplay::FlatTree>& tree() const { return tree_; }
    [[nodiscard]] std::string_view experiment() const noexcept {
        return vanilla() && climate_ ? climate_->builtin_experiment() : std::string_view{};
    }
    [[nodiscard]] std::string entry() const { return vanilla() ? std::string(experiment()) : "file/" + name_; }
    [[nodiscard]] std::string label() const { return vanilla() ? preset_ : entry(); }
    [[nodiscard]] protocol::nbt::Tag generator(std::uint64_t seed, bool bonus_chest = false,
        const gameplay::StructureSettings& structures = {}) const;
    [[nodiscard]] bool matches_generator(std::uint64_t seed, const protocol::nbt::Tag& saved,
        bool bonus_chest = false, const gameplay::StructureSettings& structures = {}) const;
    [[nodiscard]] std::expected<gameplay::BiomeField::Handle, std::string> biomes(
        const contracts::VersionBundle& bundle, std::uint64_t seed) const;
    [[nodiscard]] std::expected<void, std::string> check_pack(
        const contracts::VersionBundle& bundle, const std::filesystem::path& world) const;
    [[nodiscard]] std::expected<void, std::string> write_pack(const std::filesystem::path& world) const;

private:
    [[nodiscard]] protocol::nbt::Tag make_generator(std::uint64_t seed, bool explicit_scale, bool bonus_chest,
        const gameplay::StructureSettings& structures) const;
    WorldgenSource() = default;
    std::int32_t min_y_{};
    bool spatial_{};
    gameplay::FlatLayers layers_;
    std::optional<gameplay::FlatTree> tree_;
    std::string release_, name_, preset_;
    std::string biome_{"minecraft:plains"};
    std::vector<std::string> sets_{};
    struct Profile {
        std::string settings;
        BiomeSource source;
    };
    std::array<Profile, contracts::dimension_count> profiles_;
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

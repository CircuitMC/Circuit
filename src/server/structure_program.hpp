// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "generator_revision.hpp"
#include "structure_registry.hpp"
#include "structure_template.hpp"
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/gameplay/world_generator.hpp>

namespace circuit::server {

// Surface is the first air block above the flat layers. A supplied
// stack also allows checked continuation after terrain generation.
std::expected<gameplay::StructureProgram::Handle, std::string> flat_structure_program(
    const contracts::VersionBundle&, std::uint64_t seed, const data::DataPacks&,
    const std::string& biome, int surface, std::span<const std::string> sets,
    std::span<const gameplay::FlatLayer> layers = {}, GeneratorRevision = GeneratorRevision::original);

// Select by dimension within the same immutable spatial source used by
// the engine. A missing or incomplete generator cannot produce predictions.
std::expected<gameplay::StructureProgram::Handle, std::string> spatial_structure_program(
    const contracts::VersionBundle&, std::uint64_t seed, const data::DataPacks&,
    std::shared_ptr<const gameplay::Terrain> root, contracts::DimensionId level,
    GeneratorRevision = GeneratorRevision::original);

// The search observes the original density column and its fluids. Never
// consult a painted, adapted or already loaded surface to select a start.
// Portal probes return the highest supporting cell at or below the
// supplied Y, with or without fluid cover. Null means no such cell.
enum class StructureProbe { dry_floor, ocean_floor, solid_below, covered_below };
using StructureFloor = std::function<std::optional<int>(contracts::BlockPos, StructureProbe)>;
// Bends the ground around the structures of a column. It asks for the density
// only if there is one, and then changes it.
using StructureRelief = std::function<void(contracts::ChunkPos, const std::function<std::span<double>()>&)>;
struct BiomeMap;
struct StructureStages {
    using Source = std::shared_ptr<const gameplay::Terrain>;
    gameplay::StructureProgram::Handle index;
    StructureRelief relief;
    // A stage can replace the provisional index with one bound to
    // the terrain it received. The previous source stays immutable.
    // No callback owns a borrowed reference to a data pack. Supply the
    // matching stack and biome map while compiling this immutable stage.
    using Before = std::function<Source(Source, gameplay::StructureProgram::Handle&,
                                        const data::DataPacks&, const BiomeMap&)>;
    std::array<Before, 11> before;
};
// The program of a staged level can also paint one start over live columns.
class StructurePlacer {
public:
    virtual ~StructurePlacer() = default;
    // The columns that the box touches, as they are now.
    using Live = std::function<std::shared_ptr<const gameplay::Terrain>(const gameplay::StructureBox&)>;
    struct Painted {
        gameplay::StructureBox bounds;
        std::shared_ptr<const gameplay::Terrain> ground;
    };
    using Result = std::expected<Painted, gameplay::GenerationError>;
    [[nodiscard]] virtual Result place_start(std::string_view id, contracts::ChunkPos, const Live&, const data::DataPacks&) const = 0;
    [[nodiscard]] virtual Result place_pool(const gameplay::JigsawRequest&, const Live&, const data::DataPacks&) const = 0;
    [[nodiscard]] virtual contracts::WorldShape generated() const noexcept = 0;
    // The live terrain has to carry this very field. A world of several
    // dimensions holds a copy of it.
    [[nodiscard]] virtual gameplay::BiomeField::Handle biomes() const noexcept = 0;
};
std::expected<StructureStages, std::string> structure_stages(
    const contracts::VersionBundle&, std::uint64_t seed, const data::DataPacks&,
    contracts::DimensionId level, std::shared_ptr<const gameplay::Terrain> survey,
    contracts::WorldShape noise, StructureFloor search, int decoration_reach,
    GeneratorRevision, const BiomeMap&);

namespace jigsaw {
struct Hull;
struct TrialSettings;
struct Fortress;
struct Monument;
struct Hall;
struct Mansion;
struct PortalPattern;
struct PortalSettings;
struct SettlementElement;
struct Settlement {
    enum class Relief { none, thin, box, bury };
    unsigned ordinal{};
    Relief relief{};
    bool expansion{};
    unsigned stage{4};
    std::string anchor{};
    using Category = gameplay::BiomePopulation::Category;
    std::map<Category,gameplay::BiomePopulation::Pool> full_pools{};
};
struct TrialProcessors;
struct Hut;
enum class IglooPart { none, roof, shaft, cellar };
struct RuinLayer {
    float integrity{};
    bool cold{}, large{};
    explicit operator bool() const noexcept { return integrity > 0; }
};
struct RuinSettings {
    unsigned ordinal{};
    float large_probability{}, cluster_probability{};
    bool cold{};
};
struct Entry {
    std::string location;
    std::shared_ptr<const PreparedTemplate> geometry;
    int weight{};
    bool fossil{};
    bool treasure{};
    std::shared_ptr<const Hull> hull{};
    bool beached{};
    IglooPart igloo{};
    std::shared_ptr<const Hut> hut{};
    bool underground{};
    bool waterlog{};
    std::shared_ptr<const TrialProcessors> processors{};
    RuinLayer ruin{};
    std::shared_ptr<const PortalPattern> portal{};
    std::shared_ptr<const SettlementElement> settlement{};
    bool follows_surface{};
    std::shared_ptr<const Hall> hall{};
};
struct Pool {
    std::vector<Entry> entries;
    int total{};
    std::string fallback{"minecraft:empty"};
};
struct Fossil {
    int low{}, high{};
    bool uniform{}, thin{};
};
enum class Temple : std::uint8_t { none, desert, jungle };
struct Root {
    std::shared_ptr<const Pool> pool;
    int height{};
    unsigned depth{};
    int max_distance{};
    bool projected{};
    // An explicit position for the jigsaw block of this name in the first
    // piece, instead of the origin of the starting column.
    struct Target { std::string name; contracts::BlockPos pos; };
    std::optional<Target> target{};
    std::optional<Fossil> fossil{};
    std::optional<unsigned> treasure{};
    std::optional<unsigned> ship{};
    std::optional<unsigned> igloo{};
    std::optional<unsigned> hut{};
    std::shared_ptr<const TrialSettings> trial{};
    std::optional<RuinSettings> ruin{};
    std::shared_ptr<const PortalSettings> portal{};
    unsigned portal_ordinal{};
    std::optional<Settlement> settlement{};
    std::shared_ptr<const Fortress> fortress{};
    bool stronghold{}, buried_hold{};
    bool mine{}, mesa{};
    Temple temple{};
    bool city{};
    std::shared_ptr<const Mansion> mansion{};
    std::shared_ptr<const Monument> monument{};
    [[nodiscard]] bool masonry() const noexcept { return fortress || stronghold || mansion || city || monument || temple != Temple::none; }
    // Registry step order for surface plans containing mixed families.
    unsigned order{};
    [[nodiscard]] bool sliced() const noexcept { return ship || igloo || ruin || portal; }
    [[nodiscard]] unsigned surface_ordinal() const {
        if (portal) return portal_ordinal;
        if (ruin) return ruin->ordinal;
        return igloo ? *igloo : ship.value();
    }
    [[nodiscard]] unsigned step() const noexcept { return settlement ? settlement->stage : treasure || trial || mine ? 3u : (fossil || fortress) ? 7u : 4u; }
    [[nodiscard]] int margin() const noexcept {
        return trial || buried_hold || (fossil && fossil->thin) ||
            (settlement && settlement->relief != Settlement::Relief::none) ? 12 : 0;
    }
};
struct Catalog {
    std::map<std::string, Root, std::less<>> scripts;
    int radius{};
    contracts::DimensionId level{contracts::DimensionId::overworld};
    // Referenced by name. Reusable and cyclic pool graphs never own themselves.
    std::map<std::string, std::shared_ptr<const Pool>, std::less<>> pools;
};

Catalog resolve(const contracts::VersionBundle&, const data::DataPacks&, const StructureRegistry&,
                std::span<const std::string> biomes, std::optional<int> flat_surface,
                std::optional<contracts::WorldShape> noise = {});

Catalog resolve_flat(const contracts::VersionBundle&, const data::DataPacks&, const StructureRegistry&,
                     const std::string& biome, int surface);
} // namespace jigsaw
} // namespace circuit::server

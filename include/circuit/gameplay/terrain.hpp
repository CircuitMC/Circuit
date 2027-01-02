// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/biome_weather.hpp>
#include <circuit/gameplay/biome_population.hpp>
#include <map>
#include <circuit/gameplay/block.hpp>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace circuit::gameplay {
struct BlockEntity;
struct GameData;
struct Entity;
class RuleContext;
class StructureProgram;
struct FlatTree;
struct TreeSelector;
struct TreeLayer;
class PackedColumn;
struct PreparedColumn;
struct CachePool;

// Evaluated against the undecorated column, before the simulation can
// alter the site. A survival check precedes the tree's shape draws.
struct TreeSoil {
    bool force_dirt{true};
    bool require_sapling{};
};

// Initial terrain for one dimension. Resolve the release and material palette once.
// The sampler must be a pure function of the column coordinates and its
// immutable preset. Cells are bottom first, with X varying fastest.
class Terrain {
public:
    // A biome index and a terrain material index have distinct ranges.
    // Decorations can introduce many variants of a single block.
    using MaterialId = std::uint16_t;
    static constexpr std::size_t material_limit = 4096;
    using Cells = std::vector<MaterialId>;
    using Sample = std::function<Cells(contracts::ChunkPos)>;
    // Absolute first-free Y in Z,X order, sampled before surface painting,
    // carvers and decorations. Absence denies spatial structure placement.
    using StructureHeights = std::array<std::int16_t, 256>;
    using StructureSurvey = std::function<StructureHeights(contracts::ChunkPos)>;
    [[nodiscard]] const StructureSurvey& structure_survey() const noexcept { return survey_; }
    using Handle = std::shared_ptr<const Terrain>;

    // Natural surfaces may include falling sediment. Layered inputs
    // keep their stricter installation rules.
    enum class Materials { layered, natural };
    using WeatherTable = std::map<std::string, BiomeWeather, std::less<>>;
    [[nodiscard]] const BiomeWeather* weather(std::string_view name) const noexcept {
        const auto entry = weather_.find(name);
        return entry == weather_.end() ? nullptr : &entry->second;
    }

    using PopulationTable = std::map<std::string, BiomePopulation, std::less<>>;
    [[nodiscard]] bool has_population() const noexcept { return !population_.empty(); }
    [[nodiscard]] bool has_spawn_costs() const noexcept { return has_spawn_costs_; }
    [[nodiscard]] const BiomePopulation* population(std::string_view name) const noexcept {
        const auto entry = population_.find(name);
        return entry == population_.end() ? nullptr : &entry->second;
    }

    // Entry zero always denotes ordinary air. Other materials, including
    // cave air, occupy entries in declaration order beginning at one.
    [[nodiscard]] static std::expected<Handle, std::string> create(
        const contracts::VersionBundle& bundle, std::uint64_t seed,
        std::span<const std::string> materials, Sample sample, BiomeField::Handle biomes = {},
        std::optional<std::int32_t> sea_level = {}, Materials kind = Materials::layered,
        WeatherTable weather = {}, PopulationTable population = {},
        std::optional<contracts::ChunkPos> initial_spawn_chunk = {}, StructureSurvey survey = {});

    // The mask addresses roots, not individual trunk or leaf blocks.
    // Heights are first-free offsets above min_y in Z,X order. Zero
    // denotes a missing surface or an entirely full vertical column.
    using TreeMask = std::function<std::bitset<256>(contracts::ChunkPos, std::span<const std::uint16_t, 256>)>;

    // Evaluate the supported tree placement on the original surface,
    // including neighbouring attempts. The sampler owns its source.
    // The optional depth test includes earlier crowns in the same
    // placement stream. The heightmap still targets the original
    // surface or the first cell above the original ocean floor.
    [[nodiscard]] static std::expected<Handle, std::string> with_trees(
        const contracts::VersionBundle& bundle, Handle ground, const FlatTree& tree, TreeMask mask = {},
        std::optional<std::int32_t> max_water_depth = {}, bool ocean_floor = false, TreeSoil soil = {},
        const TreeSelector* selection = nullptr);

    // Each named placement owns a separate random stream. All placements
    // see the same substrate, then contribute to one canopy and leaf walk.
    [[nodiscard]] static std::expected<Handle, std::string> with_forest(
        const contracts::VersionBundle& bundle, Handle ground, std::span<const TreeLayer> layers);

    // A turn the generator leaves in the tick list of a new column.
    struct FluidUpdate {
        contracts::BlockPos pos;
        BlockState state;
        // Game ticks after installation. Absent, a fluid waits as long as
        // after an ordinary update of its cell.
        std::optional<std::uint8_t> delay{};
        bool block{}; // a turn of the block itself instead of its fluid
        bool operator==(const FluidUpdate&) const = default;
    };
    using FluidUpdates = std::vector<FluidUpdate>;
    using InitialFluids = std::function<void(contracts::ChunkPos, FluidUpdates&)>;

    // A pass receives the earlier layers' objects. A later write to a
    // cell must replace or erase its object, even if its state is equal.
    using BlockEntities = std::map<contracts::BlockPos, BlockEntity>;
    using InitialBlocks = std::function<void(contracts::ChunkPos, BlockEntities&)>;
    [[nodiscard]] BlockEntities initial_blocks(contracts::ChunkPos pos, const Cells& cells) const;
    [[nodiscard]] bool has_initial_blocks() const noexcept;
    // Feature entities enter the simulation once per newly created
    // column. A reload must never resurrect a removed resident.
    // Consult the live sky only when installing first-generation actors.
    // Cell and structure reconstruction never enter this callback.
    using InitialEntities = std::function<void(contracts::ChunkPos, std::vector<Entity>&, std::int64_t day_time)>;
    [[nodiscard]] std::vector<Entity> initial_entities(contracts::ChunkPos pos, std::int64_t day_time = 0) const;
    static void install_entities(RuleContext& ctx, std::span<const Entity> residents);
    // Raw column reconstruction needs no game data. A live generator
    // must be able to open the inventories its features can create.
    void check_loot(const GameData*) const;
    ~Terrain();

    // Extend one immutable source with a pure pass before fluid contacts.
    // Existing palette indices remain valid across all passes.
    [[nodiscard]] static Handle with_features(const contracts::VersionBundle&, Handle ground,
                                              std::vector<BlockState> palette, Sample sample,
                                              InitialFluids fluids = {}, InitialBlocks blocks = {},
                                              InitialEntities entities = {}, std::vector<std::string> loot_tables = {});

    // Seal a finished dimension whose pieces were written before the
    // later feature stages. Cache and dimension wrappers retain this exact
    // program. Its live pass must publish indices without rewriting cells.
    using Structures = std::shared_ptr<const StructureProgram>;
    [[nodiscard]] static Handle with_structures(Handle finished, Structures program);
    [[nodiscard]] const Structures& structures() const noexcept { return structures_; }

    // Join independently compiled levels once, after decoration. Both
    // terrain and biome lookups use the world seed and the level shape.
    [[nodiscard]] static std::expected<Handle, std::string> with_dimension(
        const contracts::VersionBundle& bundle, Handle primary, contracts::DimensionId level, Handle terrain);
    [[nodiscard]] const Terrain* select(contracts::DimensionId level) const noexcept {
        if (!contracts::valid_dimension(static_cast<std::uint8_t>(level))) return nullptr;
        if (level == contracts::DimensionId::overworld) return this;
        return others_[static_cast<std::size_t>(level) - 1].get();
    }
    [[nodiscard]] bool has_dimensions() const noexcept {
        return bool(select(contracts::DimensionId::the_nether)) || bool(select(contracts::DimensionId::the_end));
    }
    [[nodiscard]] contracts::WorldShape shape() const noexcept { return shape_; }
    [[nodiscard]] bool matches(const contracts::VersionBundle& bundle, std::uint64_t seed) const noexcept;
    [[nodiscard]] std::span<const BlockState> palette() const noexcept { return palette_; }
    [[nodiscard]] const BiomeField::Handle& biomes() const noexcept { return biomes_; }
    // Only new worlds use this search origin. It says nothing about the
    // final ground height or the spawn position stored by an existing world.
    [[nodiscard]] std::optional<contracts::ChunkPos> initial_spawn_chunk() const noexcept {
        return initial_spawn_chunk_;
    }
    // The generator's sea level, independent of any water visible in
    // a particular column. A flat source uses the floor plus one.
    [[nodiscard]] std::int32_t sea_level() const noexcept { return sea_level_; }
    [[nodiscard]] bool has_trees() const noexcept { return trees_; }
    // A later trunk can displace a previously scheduled leaf in a
    // counted placement. Preserve the original block tick target.
    [[nodiscard]] std::uint32_t covered_leaf_target() const noexcept { return covered_leaf_target_; }
    // Only for a cell that already matches the generated tree. A
    // displaced source can leave a pending water update behind.
    [[nodiscard]] bool displaced_water(contracts::BlockPos pos, BlockState generated) const {
        return displaced_water_ && displaced_water_(pos, generated);
    }
    // Aquifer reactions use the original source fields even across
    // column boundaries. Each caller receives a fresh, local site probe.
    using ContactProbe = std::function<bool(contracts::BlockPos)>;
    using ContactField = std::function<ContactProbe(contracts::ChunkPos)>;
    // Zero selects cooling alone. A positive horizontal density cell
    // width also orders the initial discharges along open water edges.
    [[nodiscard]] static std::expected<Handle, std::string> with_fluid_contacts(
        Handle ground, ContactField field, int cell_width = 0);
    // Share the immutable initial columns between first installation and
    // later comparisons for sparse saves. A zero budget disables reuse.
    [[nodiscard]] static Handle cache_columns(Handle source, std::size_t bytes = 16 * 1024 * 1024);
    // Every pass remembers its output for some sources. All passes that follow
    // keep it within this pool, which the levels of a generator can share, and
    // which another generator must not. Without a pool each has one of its own.
    using Pool = std::shared_ptr<CachePool>;
    [[nodiscard]] static Handle with_pool(Handle source, Pool pool);
    [[nodiscard]] const Pool& pool() const noexcept { return pool_; }
    // A pass that leaves a column alone, with its lists, may hand out the one
    // of the terrain below it. Null for a column that it changes.
    using Unchanged = std::function<std::shared_ptr<const PackedColumn>(contracts::ChunkPos)>;
    [[nodiscard]] static Handle with_unchanged(Handle pass, Unchanged below);
    // Only first installation consumes the queue. Regeneration for a
    // saved column uses its persisted queue, even when that queue is empty.
    [[nodiscard]] Cells column(contracts::ChunkPos pos, FluidUpdates* pending = nullptr) const;
    // The same column for a reader of a few cells, shared with the cache.
    [[nodiscard]] std::shared_ptr<const PackedColumn> packed(contracts::ChunkPos pos) const;
    // The cells, the queue and the objects of a new column. Any thread may ask,
    // and a terrain of its own shares no state with another one. An exception
    // leaves the terrain as usable as before.
    [[nodiscard]] std::shared_ptr<const PreparedColumn> prepare(contracts::ChunkPos pos) const;

private:
    Terrain();
    Terrain(const Terrain&);
    class ColumnCache;
    std::shared_ptr<ColumnCache> cache_;
    bool trees_{};
    std::uint32_t covered_leaf_target_{};
    std::string version_;
    std::uint64_t seed_{};
    contracts::WorldShape shape_{};
    std::optional<contracts::ChunkPos> initial_spawn_chunk_;
    std::int32_t sea_level_{};
    std::vector<BlockState> palette_;
    Sample sample_;
    StructureSurvey survey_;
    Structures structures_;
    std::vector<InitialFluids> initial_fluids_;
    std::vector<InitialBlocks> initial_blocks_;
    std::vector<InitialEntities> initial_entities_;
    std::vector<std::string> loot_tables_;
    std::bitset<material_limit> entity_slots_;
    std::function<Cells(contracts::ChunkPos, FluidUpdates*)> contacts_;
    std::function<bool(contracts::BlockPos, BlockState)> displaced_water_;
    BiomeField::Handle biomes_;
    WeatherTable weather_;
    PopulationTable population_;
    bool has_spawn_costs_{};
    std::array<Handle, contracts::dimension_count - 1> others_;
    Pool pool_;
    Unchanged unchanged_;
};

} // namespace circuit::gameplay

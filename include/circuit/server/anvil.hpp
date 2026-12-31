// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/structure_settings.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/nbt.hpp>
#include <optional>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// Import and export of Java Edition worlds in the Anvil format, written from
// the public format descriptions (minecraft.wiki "Region file format", "Chunk
// format", "Entity format", "Block entity format" and "Java Edition level
// format", revisions of August 2025 that describe 1.21.8).
//
// Supported: the overworld of a matching 1.21.4 (4189) or 1.21.8 (4440) world: blocks the
// reference rules model, chests, hoppers, comparators and moving pistons with
// their data, item entities, and scheduled block and fluid ticks. Everything
// else is unsupported content. By default an import that meets unsupported
// content fails and lists it; the explicit substitution policy replaces
// unsupported blocks by a stand-in of the same coarse shape (air, stone,
// glass or obsidian) and drops unsupported block entities, items and
// entities, reporting each kind. The source world is only read.
namespace circuit::gameplay { struct GameData; }
namespace circuit::server { struct RecipeBook; }

namespace circuit::server::anvil {

// Opt in to the three v15 player directories together. Both pointers are
// borrowed for the call. Named recipes survive a temporarily absent pack.
// Advancement completion and crafting indices require matching pack data.
struct PlayerFiles {
    const RecipeBook* book{};
    const gameplay::GameData* game{};
    std::size_t max_players{65536};
    std::size_t max_file_bytes{16u << 20};  // per .dat or .json, also after inflation
    std::size_t max_total_bytes{1u << 30}; // decoded player NBT, advancement and statistics JSON
    // Only this explicit mapping may read or produce level.dat Data.Player.
    // The embedded record takes precedence over a second copy in playerdata.
    std::optional<contracts::PlayerKey> local_player{};
};

// Default for legacy callers. World conversion uses VersionBundle::data_version.
inline constexpr std::int32_t supported_data_version = 4440; // Java Edition 1.21.8

// The data the block entity of a registry state's block saves when the block
// has just been placed, as both official servers write it (`release` "1.21.8"
// or "1.21.4"; checked against their reports for every block): its id
// (registry::block_entity_type), from 1.21.5 an empty component map, and the
// empty fields of its type. A block without rules of its own that a player
// places keeps an empty block entity, written out as this.
protocol::nbt::Tag default_block_entity(std::uint32_t state, std::string_view release);

// What the importer accepts, and so what the exporter may write: the levels
// of nesting in one file or chunk, and the size of a region file.
inline constexpr std::size_t max_nbt_depth = 512;
inline constexpr std::size_t max_region_bytes = std::size_t{256} << 20;

enum class Unsupported : std::uint8_t {
    reject,     // fail and report every kind of unsupported content
    substitute, // replace or drop it, and report what was changed
};

struct ImportOptions {
    Unsupported unsupported{Unsupported::reject};
    std::size_t max_chunks{65536};
    std::size_t max_chunk_bytes{std::size_t{64} << 20}; // uncompressed NBT per chunk
    // What item components may refer to: the registries the server will send
    // (with data packs, enchantments too). Absent: the bundle's public set.
    std::optional<protocol::ComponentContext> components{};
    // Whether a UUID is one of a player, of another entity, or unknown. Without
    // it a projectile's pickup mode tells the two kinds of owner apart.
    std::function<std::optional<bool>(entity::Uuid)> known_player{};
    // Opt in to persistent identities for the supported overworld. The
    // namespace belongs to the destination world and is supplied separately
    // from Anvil. A source entry without a unique nonzero UUID is given one.
    std::optional<entity::Uuid> entity_namespace{};
    std::vector<contracts::PlayerKey> reserved_players{};
    // Opt in only when the destination retains flat_biome with flat_layers.
    bool read_flat_biome{};
    // Requires read_flat_biome for a preset with no terrain layers.
    bool read_empty_flat{};
    // Also require read_empty_flat. Older consumers may only know how
    // to retain an empty generator without its optional start platform.
    bool read_void_platform{};
    // Preserve named registry block and fluid jobs after replacement. Requires
    // the v15 rules and a persistent namespace for the destination.
    bool read_tick_targets{};
    // Read complete columns in DIM-1 and DIM1, and preserve named
    // biome cells that differ from the selected overworld generator.
    // Requires v15 and a destination identity namespace.
    bool read_dimensions{};
    // Activate simple passive spawners only on explicit v15 import.
    // Other imports retain their uninterpreted block entity data.
    bool read_passive_spawners{};
    // Opt into every supported single-target cage, including the
    // passive set. The original flag alone still excludes mob targets.
    bool read_mob_spawners{};
    std::optional<PlayerFiles> players{};
    // Optional when players already names the same game data. A sealed
    // named inventory may be activated only under a complete table.
    const gameplay::GameData* loot_data{};
    // Requires v15. Preserve the generator flag and any flat override
    // list independently from the actual structures stored in columns.
    bool read_structure_settings{};
    [[nodiscard]] bool active_spawners() const noexcept {
        return read_passive_spawners || read_mob_spawners;
    }
};

// Reported only by explicit single-experiment conversion. A report
// describes its source, without enabling an experiment on a server.
struct ExperimentIdentity {
    std::string name;
    std::string fingerprint;
};

// One thing of the source world that the import changed or left out. The
// source itself is never written to.
struct ImportLoss {
    std::string place;  // "minecraft:overworld block 1 64 3", "player <uuid>", "data/scoreboard.dat"
    std::string kind;   // as counted in ImportReport::unsupported
    std::string detail; // why, or what stands there instead
    std::string name;   // the custom name and the owner, where there are any
    std::size_t count{1};
    bool operator==(const ImportLoss&) const = default;
};
// One line without a line break.
[[nodiscard]] std::string loss_text(const ImportLoss&);

struct ImportReport {
    std::string level_name;
    std::uint64_t seed{};
    std::uint64_t time{};
    contracts::BlockPos spawn{}; // the block players stand on
    std::size_t chunks{}, blocks{}, block_entities{}, entities{}, scheduled_ticks{};
    // Unsupported content by kind ("block minecraft:dirt", "entity
    // minecraft:pig", ...) and count. With the reject policy a non-empty map
    // means the import failed.
    std::map<std::string, std::size_t> unsupported;
    // The same content, one entry for each place, in reading order. Of a great
    // many places the last are only counted, in an entry without a place.
    std::vector<ImportLoss> losses;
    std::vector<std::string> notes; // data that is ignored or regenerated
    // A supported feature-free flat generator, if found in level.dat.
    gameplay::FlatLayers flat_layers{};
    // Permanent overworld forced chunks, sorted by (x, z) without duplicates.
    // The destination assigns its own ticket IDs, even for ungenerated columns.
    std::vector<contracts::ChunkPos> forced_chunks{};
    // Only read_flat_biome can select another biome.
    std::string flat_biome{"minecraft:plains"};
    std::optional<ExperimentIdentity> experiment{};
    // When present, no floor is implied by an empty layer vector.
    std::optional<gameplay::VoidPreset> void_preset{};
    float spawn_angle{}; // degrees, independent of the spawn block
    std::vector<contracts::ChunkKey> other_forced{}; // ordered Nether and End forced chunks
    // The original world creation option. Never schedule another chest
    // when importing an existing world, even if it has been removed.
    bool bonus_chest{};
    std::size_t players{};
    gameplay::StructureSettings structures{};
};

struct ImportResult {
    gameplay::WorldDump state; // all columns unloaded, no tickets
    ImportReport report;
};

// Reads the world at `source`. Fails for a world of another DataVersion, a
// malformed file, or (with the reject policy) unsupported content; the error
// then names the content kinds.
// One entity outside any world, in the form of the entity files: its "Pos"
// and "UUID" included. A field that Circuit cannot keep is an error. A
// vehicle comes first in its group and is written with its passengers. A
// witch of a raid is an error unless `leave_raid` takes her out of it.
std::expected<gameplay::Entity, std::string> read_entity(const contracts::VersionBundle& bundle,
                                                         const std::optional<protocol::ComponentContext>& components,
                                                         contracts::DimensionId level, protocol::nbt::Tag saved,
                                                         std::uint64_t now = 0,
                                                         const std::function<std::optional<bool>(entity::Uuid)>& known_player = {},
                                                         bool leave_raid = false);
std::expected<protocol::nbt::Tag, std::string> write_entity(const contracts::VersionBundle& bundle,
                                                            const std::optional<protocol::ComponentContext>& components,
                                                            contracts::DimensionId level,
                                                            const std::vector<const gameplay::Entity*>& group);


// The contents of one block outside any world, in the form of the chunk files
// without the position.
std::expected<gameplay::BlockEntity, std::string> read_block_data(const contracts::VersionBundle& bundle,
                                                                  const std::optional<protocol::ComponentContext>& components,
                                                                  gameplay::BlockState state, protocol::nbt::Tag saved,
                                                                  const gameplay::GameData* loot = nullptr);
std::expected<protocol::nbt::Tag, std::string> write_block_data(const contracts::VersionBundle& bundle,
                                                                const std::optional<protocol::ComponentContext>& components,
                                                                gameplay::BlockState state, const gameplay::BlockEntity& contents);

std::expected<ImportResult, std::string> import_world(const std::filesystem::path& source, const contracts::VersionBundle& bundle,
                                                      const ImportOptions& options = {});

struct ExportOptions {
    std::string level_name{"Circuit world"};
    std::uint64_t seed{};
    std::int32_t floor_y{-61};          // the flat generator layer for chunks the game creates later
    contracts::BlockPos spawn{0, -61, 0}; // the block players stand on
    std::optional<protocol::ComponentContext> components{}; // as for import
    // Required for an identity-bearing dump. Anvil stores the UUID on the
    // entity, but carries neither Circuit's namespace nor its logical ids.
    std::optional<entity::Uuid> expected_entity_namespace{};
    // When nonempty, encode these layers instead of the legacy floor_y.
    gameplay::FlatLayers flat_layers{};
    // Explicit permanent overworld selection, sorted by (x, z) without
    // duplicates. A dump alone cannot distinguish legacy session tickets.
    std::vector<contracts::ChunkPos> forced_chunks{};
    // A non-plains biome requires explicit layers or the void preset.
    std::string flat_biome{"minecraft:plains"};
    // With no layers, minecraft:the_void and spawn.y one below min_y.
    std::optional<gameplay::VoidPreset> void_preset{};
    float spawn_angle{}; // degrees, independent of the spawn block
    // Atomically include Nether and End folders and stored biome
    // palettes. Requires v15 and a matching world namespace.
    bool write_dimensions{};
    std::vector<contracts::ChunkKey> other_forced{};
    bool bonus_chest{};
    std::optional<PlayerFiles> players{};
    gameplay::StructureSettings structures{};
    // What the importer that is to read the world accepts. A larger chunk
    // fails the export; chunks that do not fit a region file go beside it.
    std::size_t max_chunk_bytes{ImportOptions{}.max_chunk_bytes};
    std::size_t max_region_bytes{anvil::max_region_bytes};
};

struct ExportReport {
    std::size_t chunks{}, regions{}, block_entities{}, entities{}, scheduled_ticks{};
    std::vector<std::string> notes;
    std::optional<ExperimentIdentity> experiment{};
    std::size_t players{};
};

// The directory that an export to `requested` creates: the same path without
// separators at its end, so that its staging directory lies beside it.
[[nodiscard]] std::filesystem::path export_destination(std::filesystem::path requested);

// Writes `state` as a new world at `target`, which must not exist. Fails
// without leaving a partial world in place: the world is written to a
// temporary sibling directory and renamed at the end.
std::expected<ExportReport, std::string> export_world(const gameplay::WorldDump& state, const contracts::VersionBundle& bundle,
                                                      const std::filesystem::path& target, const ExportOptions& options = {});

} // namespace circuit::server::anvil

namespace circuit::server {
struct ServerConfig;

// Imports the Anvil world at `source` as a new world in the configured world
// directory, which must not hold a world yet. New columns are generated with
// the configured floor height.
std::expected<anvil::ImportReport, std::string> import_anvil_world(const std::filesystem::path& source, const ServerConfig& config,
                                                                   const anvil::ImportOptions& options = {});
// Exports the latest durable state of the configured world directory as a new
// Anvil world at `target`. The world directory is only read.
std::expected<anvil::ExportReport, std::string> export_anvil_world(const ServerConfig& config, const std::filesystem::path& target);

// Copies the latest durable state of the world at `source` into a new world
// directory at `target` that belongs to `bundle_id` and its rule set. Between
// bundles of the same rule set, the logged ticks are replayed first. A world
// of another rule set (an earlier release's) migrates only when its log holds
// no tick after its last checkpoint: the state carries over and the new rules
// apply from then on. The source is only read. Returns the tick of the
// migrated state.
std::expected<std::uint64_t, std::string> migrate_world(const std::filesystem::path& source, const std::filesystem::path& target,
                                                        std::string_view bundle_id);
} // namespace circuit::server

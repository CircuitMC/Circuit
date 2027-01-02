// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/runtime/block_program.hpp>
#include <circuit/runtime/fault.hpp>
#include <circuit/runtime/interrupt.hpp>
#include <circuit/gameplay/score_events.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/errors.hpp>
#include <circuit/contracts/dispenser_action.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/bossbar.hpp>
#include <circuit/gameplay/command_storage.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <circuit/gameplay/scoreboard.hpp>
#include <circuit/gameplay/placement.hpp>
#include <circuit/gameplay/entity_loader.hpp>
#include <circuit/gameplay/template_host.hpp>
#include <circuit/gameplay/world_generator.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/criterion.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

// The engine facade: what everything above the simulation sees of it. The
// strict single-threaded runtime implements it, and so does an adapter over
// the oracle (tests/oracle/oracle_engine.hpp), which is its specification: in
// strict mode an implementation produces the oracle's traces, dumps and change
// feeds, tick for tick.
namespace circuit::gameplay::places { class Search; }

namespace circuit::runtime {

// Historical replays unload immediately and count down through the last
// loaded tick. Live servers also model temporary border holds and preserve
// the delay remaining at the actual unload tick.
enum class ChunkLifecycle { legacy, live };

struct EngineOptions {
    // The data packs' data the rules run with; none by default.
    std::shared_ptr<const gameplay::GameData> data;
    // The seed of every level's random and of its random-tick position state;
    // empty: both derived from the world seed. The reference harness seeds the
    // overworld's with 0.
    std::optional<std::int64_t> level_random_seed;
    // The world seed random sequences start from; empty: the world seed. The
    // reference harness's worlds have the seed 0.
    std::optional<std::int64_t> sequence_seed;
    // Flat server worlds only. Persist this setting with the world and
    // supply it again on restore. Never generate in an existing column.
    std::optional<std::int32_t> overworld_floor_y{};
    // Persist the lifecycle with the world. Replay a journal with the
    // lifecycle of its checkpoint before changing this setting.
    ChunkLifecycle chunk_lifecycle{ChunkLifecycle::legacy};
    // Exclusive with overworld_floor_y. Empty keeps the existing generator.
    gameplay::FlatLayers flat_layers{};
    // A coordinate-based feature for a zero-layer overworld. Exclusive
    // with both a legacy floor and positive flat layers.
    bool void_start_platform{};
    // One fully resolved, periodic feature over a flat dirt surface.
    std::optional<gameplay::FlatTree> flat_tree{};
    // Saved overworld spawn. Returning drops resolve its landing surface
    // against the destination after this tick's overworld updates.
    contracts::BlockPos overworld_spawn{};
    float overworld_spawn_angle{};
    // Present for deterministic spatial terrain, exclusive with flat
    // layers, a legacy floor, trees and a void platform.
    gameplay::Terrain::Handle terrain{};
    // Experimental natural animal spawning on plains or a spatial biome profile.
    // The server must persist this choice and restore it before replay.
    bool native_plains_habitat{};
    // Selected flat world setting, also used when replaying a summon.
    std::string flat_biome{"minecraft:plains"};
    // The command-storage codec depends on protocol, not installed packs.
    // Supply the same function to live execution and journal replay.
    gameplay::StorageWriter store_number{};
    // Optional, one validated generation program per dimension. Rebuild
    // the same immutable inputs on startup and before journal replay.
    gameplay::StructurePrograms structure_programs{};
    // The same bounded parser is installed during host recovery.
    BlockInterpreter block_interpreter{};
    // Placement of generator entries in a live level. Supply the same object
    // to live execution and journal replay; it reads only what it is given.
    gameplay::WorldGenerator::Handle generator{};
    // Reads summon data. Without it such a command is refused.
    gameplay::EntityLoader load_entity{};
    // Contents of saved structures, given to live execution and replay alike.
    gameplay::TemplateHost::Handle templates{};
    // Only read while the engine is made. Once it is set, the construction
    // ends with Interrupted.
    const std::atomic<bool>* interrupt{};
};

// Small, owned projection of the last completed tick for client updates.
struct Globals {
    gameplay::Weather weather{};
    std::int64_t day_time{};
    bool daylight_cycle{};
    std::optional<std::uint8_t> default_game_mode{};
    std::optional<contracts::SetWorldSpawn> world_spawn{};
    contracts::WorldBorder border{};
    bool difficulty_locked{};
    bool operator==(const Globals&) const = default;
};

// Net differences in final state, independent of ordered effects and
// checkpoint bookkeeping. Each list is in ascending (level, position or
// id) order and names each thing once.
//
// The inhabited time of a column grows in every tick near a player. A
// column in which nothing else changed is not in `chunks`: no light, client
// or activity follows from its age. PersistenceChanges names it.
struct ChangeFeed {
    struct Block {
        contracts::DimensionId level{};
        contracts::BlockPos pos;
        gameplay::BlockState state; // the state at the end of the tick
        bool operator==(const Block&) const = default;
    };
    std::vector<Block> blocks; // positions whose state at the end of the tick differs from the start
    std::vector<std::pair<contracts::DimensionId, contracts::BlockPos>> block_entities; // created, removed or changed
    std::vector<std::pair<contracts::DimensionId, contracts::EntityId>> entities;       // added, removed or changed
    std::vector<std::pair<contracts::DimensionId, contracts::ChunkPos>> chunks;         // whose chunk record changed, see above
    // The world's own state changed: day time, weather, difficulty, game
    // rules, tickets, player inventories or maps.
    bool world{};
    bool operator==(const ChangeFeed&) const = default;
};

// Parts of a checkpoint that differ from the previous tick, including
// deletions and unloaded data. Keys are sorted and unique. Persist an empty
// list when the last entry disappears. A column change alone does not mark
// the level header. Moving an entity marks both of its columns.
struct PersistenceChanges {
    bool world{}; // everything outside WorldDump::levels, including the clock and next entity ID
    // Level membership, counters, activity, random state, presences and block event FIFO.
    std::vector<contracts::DimensionId> levels;
    // Chunk records, blocks, block entities, entities, both tick lists and torch turn-offs.
    std::vector<contracts::ChunkKey> columns;
    bool operator==(const PersistenceChanges&) const = default;
};

// What closing the last tick inspected in order to publish its result.
// These counts bound the cost by what changed, independently of timing.
struct CloseWork {
    std::size_t columns{}; // column records and payloads compared or copied
    std::size_t blocks{};  // block cells compared or copied
    std::size_t records{}; // entities, block entities, pending ticks, inventories and maps
    bool operator==(const CloseWork&) const = default;
};

struct SectionLight {
    // section_local_index order, even index in the low nibble.
    std::array<std::uint8_t, 2048> block{}, sky{};
    bool operator==(const SectionLight&) const = default;
};

// An owned view of one loaded column. Reads of other columns, advance()
// and destruction of the engine leave the snapshot intact.
struct ColumnSnapshot {
    using Blocks = std::array<gameplay::BlockState, 4096>;
    contracts::ChunkKey key;
    std::uint32_t generation{};
    contracts::Tick tick{};
    std::int32_t min_y{};
    // One entry per section, from min_y upwards, in section_local_index
    // order within a section. A null entry means all ordinary air.
    std::vector<std::shared_ptr<const Blocks>> sections;
    std::vector<std::pair<contracts::BlockPos, gameplay::BlockEntity>> block_entities; // by position
    std::vector<gameplay::Entity> entities; // by ID, omitting entities awaiting return
    // Light uses the start of the tick, as in light(). A restored world
    // starts with its own light baseline. On first load or reload the
    // column has no sample yet (nullopt and an empty vector). Otherwise
    // there is one entry per section, including fully dark sections.
    // With upper light enabled, a final entry follows the block sections
    // exactly when block light reaches the air above the build limit.
    std::optional<contracts::Tick> light_tick;
    std::vector<SectionLight> light;
    gameplay::ColumnBiomes biomes{};
    // Optional coverage of the light sample. Bit i + 1 denotes physical
    // section i, with one extra section at each end. Each occupied section
    // in the 3 by 3 column neighbourhood covers itself and one layer above
    // and below. Unknown neighbours or a missing sample leave this unset.
    // A known empty neighbourhood has an engaged mask of zero.
    std::optional<std::uint32_t> light_sections{};
};

// Final values of player inventory slots touched by a command prefix.
// Repeated writes have distinct event records but a single owned value.
struct CommandSlot {
    contracts::PlayerKey player;
    std::uint8_t slot; // player_slots denotes the cursor
    contracts::ItemStack value;
    bool operator==(const CommandSlot&) const = default;
};

// Ordered outcomes, including silent record creation on division errors.
// A successful scalar write returns its new value. For a binary operation
// the source may also change or be created, so preserve its final value.
struct ScoreUpdate {
    std::uint64_t admission;
    contracts::ScoreMutation command;
    gameplay::ScoreResult result;
    std::optional<std::int32_t> source{};
    gameplay::ScoreProfiles profiles{};
    bool operator==(const ScoreUpdate&) const = default;
};

// Entity removals and automatic values have no admission. Place them after this many ordinary
// score, boss bar, storage and placement receipts since the tick began.
// Equal counts preserve actual order across prefix slices. A nonempty
// change uses the zero UUID. A removal always has a nonzero UUID.
struct ScoreRelease {
    std::size_t preceding;
    entity::Uuid holder;
    std::optional<gameplay::ScoreNotice> change{};
    bool operator==(const ScoreRelease&) const = default;
};

// Outcomes use the same admission order as scores, including failed writes.
struct BossUpdate {
    std::uint64_t admission;
    contracts::BossMutation command;
    gameplay::BossResult result;
    bool operator==(const BossUpdate&) const = default;
};

struct StorageUpdate {
    std::uint64_t admission;
    contracts::CommandStorage command;
    gameplay::StorageResult result;
    bool operator==(const StorageUpdate&) const = default;
};

// One order key for the entire committed group. Nested assignments
// never borrow the admission of another player or another input.
struct PlacementUpdate {
    std::uint64_t admission;
    contracts::StoredPlacement command;
    gameplay::PlacementResult result;
    bool operator==(const PlacementUpdate&) const = default;
};

// Only the visible status needed for a player struck during a frozen
// Riptide turn. No other inventory or profile data leaves the open tick.
struct SpinVitals {
    float health{}, absorption{};
    std::int32_t food{};
    float saturation{};
    bool operator==(const SpinVitals&) const = default;
};

// Frozen crafting updates are additive. Empty, replacement and removal
// requests still use the normal world step. The bounds come from the
// active data packs, whose crafting ordinals are independent of the UI.
[[nodiscard]] inline bool frozen_recipe_grant(const contracts::KnowRecipes& update,
                                               const gameplay::GameData* data) noexcept {
    if (!data || update.player == contracts::PlayerKey{} || !update.known || update.replace ||
        (!update.journal && update.recipes.empty()) || update.recipes.size() > contracts::max_known_recipes)
        return false;
    for (auto index : update.recipes) if (index >= data->crafting.size()) return false;
    return true;
}

using RecipeGrants = std::map<contracts::PlayerKey, std::vector<std::uint32_t>>;

struct CommandPrefix {
    contracts::Tick target;
    std::uint64_t first_root;
    std::vector<contracts::TraceRecord> events;
    std::vector<CommandSlot> slots; // unique, ordered by player and slot
    std::vector<ScoreUpdate> scores{};
    std::vector<BossUpdate> bossbars{};
    std::vector<StorageUpdate> command_storage{};
    std::vector<PlacementUpdate> placements{};
    // In bundle_use(drop) order. The open tick still owns the real
    // entities, while viewers read a baseline from before each spawn.
    std::vector<gameplay::Entity> bundle_drops{};
    // One immutable appearance per crossbow_shot_sound in launch order.
    std::vector<gameplay::Entity> crossbow_projectiles{};
    // PlayerUse launches pre-debit copies without a crossbow cue.
    std::vector<gameplay::Entity> hand_fireworks{};
    // Immutable births in restricted block interactions, including any
    // additional drops from immediate neighbor reactions.
    std::vector<gameplay::Entity> block_use_drops{};
    // Tridents retain the item after wear. A spin has no projectile.
    // Only actors in this group can appear in the spin map. A missing
    // entry for a requested spin means that it has ended or did not start.
    std::vector<gameplay::Entity> thrown_tridents{};
    std::map<contracts::PlayerKey, std::uint8_t> active_spins{};
    std::map<contracts::PlayerKey, SpinVitals> spin_vitals{};
    std::vector<gameplay::Entity> spin_drops{}; // item and experience births in receipt order
    // Fish bucket operations may create an item before or after the
    // capture or release. Keep only their births, in spawn order.
    std::vector<gameplay::Entity> fish_bucket_spawns{};
    // Snapshot after the frozen player turn, including its side payloads.
    // Each player may occur once per prefix. Death drops follow the spawn
    // records and protection payloads are keyed by the rescue record.
    std::map<contracts::PlayerKey, gameplay::PlayerInventory> frozen_players{};
    std::vector<gameplay::Entity> frozen_drops{};
    std::map<contracts::OrderKey, gameplay::food::Protection> frozen_protections{};
    // Sorted unique crafting indices from this group's successful grants
    // that the target knows at the end of the group, including repeats.
    RecipeGrants recipe_grants{};
    // The final journal of each player with an applied replacement.
    std::map<contracts::PlayerKey, contracts::Knowledge> journals{};
    // Casts create a hook. A catch can create one stack and one orb.
    // Birth order is the order in the immutable command records.
    std::vector<gameplay::Entity> fishing_entities{};
    std::vector<ScoreRelease> score_releases{};
    // One final visible inventory per campfire whose slots or block
    // changed in this batch. Clocks never travel to observers.
    std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, std::vector<contracts::ItemStack>> campfires{};
    // Final sign text per changed cell. Listeners never see the editor key.
    std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, gameplay::SignRecord> signs{};
    std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, contracts::Blob> banners{};
    // A committed trade can change a customer, a seller and several
    // entities without advancing the surrounding world's clocks.
    std::map<contracts::PlayerKey, gameplay::MerchantSession> trades{};
    std::map<std::pair<contracts::DimensionId, contracts::EntityId>, gameplay::Entity> sellers{};
    std::vector<gameplay::Entity> trade_births{};
    // One birth image per placement or spilled stack, in trace order.
    // Both rail and water vehicles share the final surviving image.
    std::vector<gameplay::Entity> cart_births{};
    std::map<std::pair<contracts::DimensionId, contracts::EntityId>, gameplay::Entity> carts{};
    // Boat motion can also move a passenger who sent no input. Sample
    // their final pose without simulating a frozen turn or ticking the AI.
    std::map<contracts::PlayerKey, gameplay::PlayerAvatar> riders{};
    std::map<std::pair<contracts::DimensionId, contracts::EntityId>, gameplay::Entity> passengers{};
    std::map<std::pair<contracts::DimensionId, contracts::EntityId>, gameplay::Entity> leashes{};
    std::map<std::pair<contracts::DimensionId, contracts::EntityId>, gameplay::Entity> lead_drops{};
    // The target visible at the end of a group that wrote a conduit.
    // A present cell can have no target. Ambient timers stay private.
    std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, std::optional<entity::Uuid>> conduits{};
    // Final material for trial updates. The view emits only the
    // spawner's selection or the vault's public display.
    std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, contracts::trial::Record> trials{};
    std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, contracts::Brushable> excavations{};
    // The fields of edited structure and jigsaw blocks.
    std::map<std::pair<contracts::DimensionId, contracts::BlockPos>, contracts::editor::Record> editors{};
    bool operator==(const CommandPrefix&) const = default;
};

class Engine {
public:
    virtual ~Engine() = default;
    Engine() = default;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Execute the next nonempty group of commands of the upcoming tick.
    // Results own just this group's visible events and final menu-zero
    // values, including full stack components. This closes no tick and
    // makes no durability guarantee. During this phase time() reports
    // the last completed tick. Other than entity_occupied(), no state
    // reader may be used. Finish with advance(tail), possibly empty.
    // The completed tick includes all prefixes, in order, exactly once.
    // Invalid inputs are refused before the group begins. As with
    // advance(), discard the engine after an execution failure.
    [[nodiscard]] virtual CommandPrefix apply_command_prefix(const std::vector<contracts::Command>& commands);

    // Entity reservations can change during a command group. Check the
    // current index, including unloaded entities, before admitting a player.
    [[nodiscard]] virtual bool entity_occupied(entity::Uuid uuid) const;

    // Executes one logical tick with the commands admitted for it. A failure
    // (an exceeded capacity) throws and leaves the engine unusable; logical
    // ticks are never skipped or repeated.
    virtual void advance(const std::vector<contracts::Command>& commands) = 0;
    // After advance() or apply_command_prefix() threw: the unit that was
    // running, empty when the work belonged to none. Null for a usable
    // engine and for one that does not keep track.
    [[nodiscard]] virtual const FaultUnit* fault_unit() const noexcept { return nullptr; }
    // The last tick run (0 before the first).
    [[nodiscard]] virtual contracts::Tick time() const = 0;
    // Read between ticks on the simulation thread. All returned references
    // expire at the next prefix, advance() or destruction. Reading them
    // never consumes a result. At construction (including restore) there
    // is no previous tick to publish, and all change and event lists are empty.

    // The trace of the last tick, empty when diagnostics are disabled.
    // events() always retains the same keys, payloads and order.
    [[nodiscard]] virtual const std::vector<contracts::TraceRecord>& trace() const = 0;
    // The canonical state at the end of the last tick; an engine restored
    // from it continues exactly as this one would.
    [[nodiscard]] virtual gameplay::WorldDump dump() const = 0;
    struct DragonBar {
        entity::Uuid identity;
        float progress;
        bool sample_audience;
        bool operator==(const DragonBar&) const = default;
    };
    // UI queries must not copy the world or activate a suspended dragon.
    [[nodiscard]] virtual std::optional<DragonBar> dragon_bar() const { return {}; }
    // Borrowed through the next simulation change.
    [[nodiscard]] virtual const gameplay::RaidState* raids() const { return nullptr; }
    [[nodiscard]] virtual Globals globals() const = 0;
    // The snapshot owns its contents. The receipt span expires at the
    // next prefix, advance or engine destruction.
    [[nodiscard]] virtual gameplay::ScoreSnapshot score_snapshot() const { return {}; }
    [[nodiscard]] virtual std::span<const ScoreUpdate> score_updates() const { return {}; }
    [[nodiscard]] virtual const BlockEffects& block_effects() const {
        static const BlockEffects empty{};
        return empty;
    }
    [[nodiscard]] virtual std::span<const ScoreRelease> score_releases() const { return {}; }
    [[nodiscard]] virtual gameplay::BossSnapshot boss_snapshot() const { return {}; }
    [[nodiscard]] virtual std::span<const BossUpdate> boss_updates() const { return {}; }
    [[nodiscard]] virtual gameplay::StorageSnapshot storage_snapshot() const { return {}; }
    // The structures of the world; shares their data.
    [[nodiscard]] virtual contracts::editor::TemplateLibrary structure_templates() const { return {}; }
    [[nodiscard]] virtual std::span<const StorageUpdate> storage_updates() const { return {}; }
    // For command suggestions: the random sequences used so far, and the
    // waiting functions with '#' before a tag, each in ascending order.
    [[nodiscard]] virtual std::vector<std::string> sequence_names() const { return {}; }
    [[nodiscard]] virtual std::vector<std::string> scheduled_functions() const { return {}; }
    // The state of a named sequence, or the one it would start with. All
    // dimensions share them under the current rules (structloot/levels).
    // None for an engine that does not tell it.
    [[nodiscard]] virtual std::optional<gameplay::RandomSequence> random_sequence(
        const std::string&, const gameplay::SequenceIdHash&) const { return std::nullopt; }
    [[nodiscard]] virtual std::span<const PlacementUpdate> placement_updates() const { return {}; }
    // A missing map returns nullptr. The pointer is valid until the next
    // advance or the destruction of this engine.
    [[nodiscard]] virtual const gameplay::MapData* map(std::int32_t id) const = 0;
    [[nodiscard]] virtual const ChangeFeed& changes() const = 0;
    // Ordered inputs to the player view, even when changes() is empty.
    // Preserve order and multiplicity, including command boundaries,
    // entity payloads and sound exclusions. See visible_events().
    [[nodiscard]] virtual const std::vector<contracts::TraceRecord>& events() const = 0;
    [[nodiscard]] virtual const PersistenceChanges& persistence() const = 0;
    // Zero for an executor that does not count its work.
    [[nodiscard]] virtual CloseWork close_work() const { return {}; }
    // Sorted, unique loaded columns whose light may have changed since
    // the previous observation, including newly available samples and
    // affected neighbours. Extra candidates are allowed. On restore build
    // a new baseline with column(), without replaying old notifications.
    [[nodiscard]] virtual const std::vector<contracts::ChunkKey>& light_candidates() const = 0;
    // Read existing starts and references without acquiring a ticket.
    // Unloaded and unfinished columns may own a start. A missing result
    // means that the source is unknown, an empty index means no entries.
    [[nodiscard]] virtual std::optional<gameplay::ColumnStructures> structure_index(contracts::ChunkKey) const {
        return std::nullopt;
    }

    // Stable through read-only operations on this closed turn.
    [[nodiscard]] virtual const gameplay::StructureProgram* structure_program(contracts::DimensionId) const {
        return nullptr;
    }
    [[nodiscard]] virtual const gameplay::StructureOrigins& structure_origins(contracts::DimensionId) const {
        static const gameplay::StructureOrigins empty;
        return empty;
    }

    // Offers the search every point of interest of the known columns in its
    // reach, loaded or not.
    virtual void find_place(contracts::DimensionId, gameplay::places::Search&) const {}

    // Final state plus the light sample described above. Missing or saved
    // columns have no snapshot.
    [[nodiscard]] virtual std::optional<ColumnSnapshot> column(contracts::ChunkKey key) const = 0;
    // The same metadata, section count and light as column(). The block
    // contents, biomes, entities and block entities may be omitted.
    [[nodiscard]] virtual std::optional<ColumnSnapshot> column_light(contracts::ChunkKey key) const {
        return column(key);
    }
    // The generation of that snapshot, and whether there is one.
    [[nodiscard]] virtual std::optional<std::uint32_t> generation(contracts::ChunkKey key) const {
        const auto image = column(key);
        return image ? std::optional(image->generation) : std::nullopt;
    }

    // Motion at the start of the last tick, before any commands, including
    // stored columns. A saved piston can retract as soon as its column loads.
    // Before the first advance this reads the initial or restored state.
    // Absent for any position without a moving piston in that snapshot.
    [[nodiscard]] virtual std::optional<gameplay::Motion> piston_motion_at_start(contracts::DimensionId level,
                                                                               contracts::BlockPos pos) const = 0;

    // Reads of the state at the end of the last tick, in a level.
    // out_of_bounds outside the world height, unloaded_chunk where no column
    // is loaded.
    [[nodiscard]] virtual contracts::Result<gameplay::BlockState> block(contracts::DimensionId level, contracts::BlockPos pos) const = 0;
    // Same zoomed biome used by gameplay, without acquiring a ticket.
    // Empty if unavailable. The name is borrowed until the next advance.
    [[nodiscard]] virtual std::string_view biome_at(contracts::DimensionId, contracts::BlockPos) const { return {}; }
    // Projection-only engines without a generator can omit this query.
    [[nodiscard]] virtual const gameplay::BiomeWeather* overworld_weather(std::string_view) const { return nullptr; }
    [[nodiscard]] virtual std::optional<std::int32_t> overworld_sea_level() const { return {}; }
    // A block entity, or nullopt where the position has none.
    [[nodiscard]] virtual contracts::Result<std::optional<gameplay::BlockEntity>> block_entity(contracts::DimensionId level,
                                                                                               contracts::BlockPos pos) const = 0;
    // Owned inventory at the end of the tick, absent exactly when the
    // canonical state has no inventory for this key.
    [[nodiscard]] virtual std::optional<gameplay::PlayerInventory> player(contracts::PlayerKey key) const;
    // Resolved actions of this exact death_protection event. The pointer
    // is valid until the next advance. A non-protection key returns null.
    [[nodiscard]] virtual std::span<const gameplay::Criterion> criteria() const { return {}; }
    [[nodiscard]] virtual std::span<const gameplay::CartStep> cart_path(
        contracts::DimensionId, contracts::EntityId) const { return {}; }
    [[nodiscard]] virtual const gameplay::food::Protection* death_protection(contracts::OrderKey) const {
        return nullptr;
    }

    // The exact assignment observed in this step, until the next
    // advance. Null for unrelated keys and engines without observers.
    [[nodiscard]] virtual const contracts::DispensedEquipment* dispensed_equipment(contracts::OrderKey) const {
        return nullptr;
    }

    // A single accepted stack belongs to its loot_granted record.
    [[nodiscard]] virtual const contracts::ItemStack* granted_item(contracts::OrderKey) const {
        return nullptr;
    }

    // An entity of the level; nullopt when it is in no level or another one.
    // At birth or return in the most recent tick, before movement, pickup
    // or removal. Unlike the trace this owns the UUID and stack components.
    [[nodiscard]] virtual std::optional<gameplay::Entity> appearance(contracts::DimensionId, contracts::EntityId) const {
        return std::nullopt;
    }
    [[nodiscard]] virtual std::optional<gameplay::Entity> entity(contracts::DimensionId level, contracts::EntityId id) const = 0;
    // Block and sky light as read by the rules during the last tick, from
    // its starting state (the restored state before the first advance).
    // 0 and 0 where no column was loaded at that point.
    [[nodiscard]] virtual std::pair<std::uint8_t, std::uint8_t> light(contracts::DimensionId level, contracts::BlockPos pos) const = 0;

    // Loaded entities whose feet are within radius cells of center in X
    // and Z, in unspecified order. Borrow until the next engine mutation.
    // An executor without the query returns nullopt.
    [[nodiscard]] virtual std::optional<std::vector<const gameplay::Entity*>> entities_near(
        contracts::DimensionId, contracts::BlockPos, std::uint8_t) const { return std::nullopt; }

    // Visit each entity available through entity(level, id) exactly once,
    // in unspecified order. A reference lasts only for that callback.
    // Read between ticks and do not advance the engine from the callback.
    // False means the query is unavailable and no callback was made.
    [[nodiscard]] virtual bool visit_loaded_entities(
        contracts::DimensionId, const std::function<void(const gameplay::Entity&)>&) const { return false; }
};

// Makes an engine for a bundle and world seed: a new world, or one that
// continues from `state` when it is given. A bundle without executable rules
// and a state the rules never produce throw std::invalid_argument.
using EngineFactory = std::function<std::unique_ptr<Engine>(const contracts::VersionBundle& bundle, std::uint64_t seed,
                                                            const EngineOptions& options, const gameplay::WorldDump* state)>;

// The change feed between two canonical dumps of consecutive ticks: what an
// implementation's changes() must equal. Implementations keep their own
// bookkeeping; this is the definition they are tested against.
ChangeFeed changes_between(const gameplay::WorldDump& before, const gameplay::WorldDump& after);

// Reference projections for checking implementations against canonical
// dumps and a complete trace. The view may filter recipients separately.
PersistenceChanges persistence_between(const gameplay::WorldDump& before, const gameplay::WorldDump& after);
std::vector<contracts::TraceRecord> visible_events(std::span<const contracts::TraceRecord> trace);

// Project a single group before later commands can overwrite its slots.
CommandPrefix capture_command_prefix(contracts::Tick target, std::uint64_t first_root,
                                     std::span<const contracts::TraceRecord> records,
                                     const std::map<contracts::PlayerKey, gameplay::PlayerInventory>& inventories,
                                     const std::map<std::pair<contracts::DimensionId, contracts::EntityId>,
                                                    gameplay::Entity>& appearances = {},
                                     std::span<const contracts::Command> admitted = {},
                                     const std::map<contracts::OrderKey, gameplay::food::Protection>& protections = {},
                                     const std::function<const gameplay::BlockEntity*(
                                         contracts::DimensionId, contracts::BlockPos)>& block_entity = {},
                                     const std::function<const gameplay::Entity*(
                                         contracts::DimensionId, contracts::EntityId)>& cart = {});

} // namespace circuit::runtime

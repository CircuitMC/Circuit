// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/dispenser_action.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/biome_population.hpp>
#include <circuit/gameplay/stance.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/entity_loader.hpp>
#include <circuit/gameplay/function_schedule.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/structures.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/criterion.hpp>
#include <circuit/gameplay/score_events.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace circuit::gameplay {
class StructureWindow;
class Scoreboard;
struct BiomeWeather;
class WorldGenerator;
class TemplateHost;
class TouchedState;
using contracts::TraceKind;

[[nodiscard]] inline bool arrow_shooter(const Entity& e) noexcept {
    return e.skeleton_family() || e.kind == EntityKind::piglin || e.kind == EntityKind::pillager ||
           e.kind == EntityKind::illusioner;
}

[[nodiscard]] inline bool projectile_shooter(const Entity& entity) noexcept {
    return entity.fire_mob() || entity.kind == EntityKind::witch || entity.kind == EntityKind::breeze ||
           entity.kind == EntityKind::wither || entity.kind == EntityKind::shulker ||
           entity.kind == EntityKind::snow_golem ||
           entity.kind == EntityKind::drowned || arrow_shooter(entity) ||
           entity.kind == EntityKind::ender_dragon;
}

// Keep a single UUID index for lookups that survive a logical rekey.
// A new holder can be a mob which never fires a projectile.
[[nodiscard]] inline bool indexed_actor(const Entity& e) noexcept {
    return projectile_shooter(e) || e.leash_body();
}

// Per-root state of immediate update propagation (observed in target-version
// traces). Neighbor and shape updates are queued entries. An entry emitted
// while another runs joins the current layer; after each delivery the layer is
// pushed so that its entries run in emission order before the next sibling
// delivery (depth-first). An entry emitted outside a chain starts one, which
// lasts until the queue empties. A chain counts the entries added to it; once
// the count reaches the version limit, new entries are dropped while queued
// entries still run. Shape-update nesting is limited separately.
struct NeighborUpdater {
    enum class Kind : std::uint8_t {
        neighbors, // six neighbors of `source`, in update order, except `skip`
        single,    // one neighbor update to `target`
        shape,     // one shape update to `target`
    };
    struct Entry {
        Kind kind{};
        BlockPos source;
        BlockPos target;
        std::uint8_t next{};   // Next direction index of a `neighbors` entry.
        std::int8_t skip{-1};  // Direction not notified, or -1.
        std::uint16_t depth{}; // Nesting of a `shape` entry.
        // The block the update comes from, as the target versions name it:
        // the block a change replaced, or the block that sends the update.
        BlockState cause{};
    };
    std::vector<Entry> stack;
    std::vector<Entry> layer;
    bool running{};
    bool truncated{};
    std::uint64_t count{};       // Entries added to the current chain.
    std::uint16_t shape_depth{}; // Nesting of the shape entry being delivered; 0 otherwise.
    std::optional<BlockPos> dropless; // A block here that breaks leaves no drops.
    std::optional<BlockPos> unheard;  // Nobody is told that a block here breaks.
    void reset() noexcept {
        stack.clear();
        layer.clear();
        running = false;
        truncated = false;
        count = 0;
        shape_depth = 0;
        dropless.reset();
        unheard.reset();
    }
};

// The blocks that players' uses have replaced since the commands of a tick
// began, as they were. A player who breaks a block at once chose to when the
// tick began, and may not take away what another has just put there. Neither
// saved nor compared: it is empty between ticks.
struct ReplacedBlocks {
    struct Cell {
        contracts::DimensionId dimension{};
        BlockPos pos;
        BlockState before;
    };
    std::vector<Cell> cells;
    bool open{}; // While a player's use runs.
    void reset() noexcept {
        cells.clear();
        open = false;
    }
    [[nodiscard]] const BlockState* before(contracts::DimensionId dimension, BlockPos pos) const noexcept {
        for (const auto& cell : cells)
            if (cell.dimension == dimension && cell.pos == pos) return &cell.before;
        return nullptr;
    }
    void note(contracts::DimensionId dimension, BlockPos pos, BlockState now) {
        if (open && !before(dimension, pos)) cells.push_back({dimension, pos, now});
    }
};

// One 16x16x16 section of blocks in the paletted layout of the protocol's
// chunk data: each block is an index into `palette`, packed `bits` to a value
// in 64-bit words from the lowest bits up, `per_word` values to a word, none
// spanning two words, in section_local_index order (y, then z, then x). With
// `bits` 0 every block is palette[0] and `words` is unused. The view borrows
// the executor's storage; the executor keeps it valid while a cursor holds it.
struct SectionView {
    const BlockState* palette{};
    const std::uint64_t* words{};
    std::uint8_t bits{};
    std::uint8_t per_word{}; // 64 / bits; set by make()

    // A view of packed values (bits 1 to 32), or of one state for the whole
    // section (bits 0).
    static constexpr SectionView make(const BlockState* palette, const std::uint64_t* words, std::uint8_t bits) noexcept {
        return {palette, words, bits, bits == 0 ? std::uint8_t{0} : static_cast<std::uint8_t>(64 / bits)};
    }
    [[nodiscard]] BlockState at(std::uint32_t index) const noexcept {
        if (bits == 0) return palette[0];
        const auto word = words[index / per_word];
        const auto shift = (index % per_word) * bits;
        const auto mask = (std::uint64_t{1} << bits) - 1;
        return palette[(word >> shift) & mask];
    }
};

// Everything a rule may do to the world. An executor implements it over its
// own storage and ordering machinery: the sequential oracle applies effects
// immediately; the parallel runtime restricts access to one region and stages
// level-wide counters until commit. Rules hold no pointers across calls except
// the block-entity and entity pointers documented below.
//
// A context acts in one level at a time (dimension()): every position, chunk,
// entity and scheduled tick it names is that level's. Rules never reach into
// another level. A command dispatcher binds each target to its level
// and restores the source level before writing results.
class RuleContext {
    friend class CommandActorLevel;
    friend class StateWard;
public:
    explicit RuleContext(const contracts::VersionBundle& bundle, const GameData* data = nullptr) noexcept
        : bundle_(&bundle), data_(data), shape_(&bundle.world) {}
    virtual ~RuleContext() = default;
    RuleContext(const RuleContext&) = delete;
    RuleContext& operator=(const RuleContext&) = delete;

    [[nodiscard]] const contracts::VersionBundle& bundle() const noexcept { return *bundle_; }
    [[nodiscard]] contracts::DimensionId dimension() const noexcept { return dimension_; }
    // The build height of the current level.
    [[nodiscard]] const contracts::WorldShape& world() const noexcept { return *shape_; }

    // Read the biome at a block without loading or generating a stored
    // column. The returned name is borrowed until the next mutation.
    [[nodiscard]] virtual std::string_view biome_at(BlockPos) const { return {}; }
    // Places features, jigsaws and structures of the data packs in a live level
    // (world_generator.hpp). Null in a world without that service.
    [[nodiscard]] virtual const WorldGenerator* generator() const noexcept { return nullptr; }
    // Reads summon data (entity_loader.hpp). Null without that service.
    [[nodiscard]] virtual const EntityLoader* entity_loader() const noexcept { return nullptr; }
    // The save format and the data packs behind saved structures
    // (template_host.hpp), and the structures this world knows itself.
    [[nodiscard]] virtual const TemplateHost* template_host() const noexcept { return nullptr; }
    [[nodiscard]] virtual contracts::editor::TemplateLibrary* templates() noexcept { return nullptr; }
    // A player has saved a structure to a file of this name.
    virtual void structure_saved(const std::string&, contracts::editor::TemplateHandle) {}
    // Every biome cell of a loaded column, whether stored or generated.
    // Replacing them keeps the column's blocks, light and entities.
    [[nodiscard]] virtual std::optional<ColumnBiomes> column_biomes(ChunkPos) const { return {}; }
    virtual void replace_biomes(ChunkPos, ColumnBiomes) { throw std::logic_error("biome edits unavailable"); }
    // Flat and empty Overworld generators use the first level above the minimum.
    [[nodiscard]] virtual bool has_spawn_costs() const noexcept { return false; }
    // A present pool overrides just one category. Terrain still owns the cost of a spawn.
    // The lookup may read the current floor through the block cursor.
    [[nodiscard]] virtual const BiomePopulation::Pool* structure_population(
        contracts::BlockPos, BiomePopulation::Category) { return nullptr; }
    [[nodiscard]] virtual std::optional<contracts::BlockPos> dolphin_site(contracts::BlockPos) const { return {}; }
    [[nodiscard]] virtual std::optional<MapTarget> map_target(BlockPos, std::span<const std::string>, bool /*unused*/ = true) const { return {}; }
    virtual bool claim_map_target(const MapTarget&) { return false; }
    [[nodiscard]] virtual std::optional<contracts::BlockPos> eye_site(contracts::BlockPos) const { return {}; }
    [[nodiscard]] virtual bool black_cat_site(contracts::BlockPos) const noexcept { return false; }
    [[nodiscard]] virtual const BiomePopulation* biome_population(std::string_view) const noexcept { return nullptr; }
    [[nodiscard]] virtual const BiomeWeather* overworld_weather(std::string_view) const noexcept { return nullptr; }
    [[nodiscard]] virtual std::int32_t overworld_sea_level() const noexcept { return bundle().world.min_y + 1; }
    // Age in the active dimension, including retained columns. Never creates
    // or loads a column. Unvisited columns have no accumulated time.
    [[nodiscard]] virtual std::int64_t inhabited_time(ChunkPos) const { return 0; }
    // Data-pack data, or nullptr: the rules then use the public registry data.
    [[nodiscard]] const GameData* data() const noexcept { return data_; }
    // The name of the pack's damage type that a command deals at the moment.
    std::string_view pack_damage{};
    [[nodiscard]] const recipes::Cooking* furnace_recipe(BlockState furnace, const ItemStack& input);
    NeighborUpdater& updater() noexcept { return updater_; }
    ReplacedBlocks& replaced() noexcept { return replaced_; }

    [[nodiscard]] virtual Tick now() const = 0;
    // Unloaded chunks and positions outside the world height read as the
    // sentinel. A read inside the section the cursor holds is served inline
    // from the executor's storage; any other goes to load_block.
    BlockState block(BlockPos pos) {
        if (cursor_holds(pos)) return cursor_.view.at(contracts::section_local_index(pos));
        return load_block(pos);
    }
    // Raw write without reactions. Precondition: block(pos) is not the sentinel.
    virtual void write_block(BlockPos pos, BlockState state) = 0;
    // A game rule's value (gameplay::game_rule_value).
    virtual std::int32_t game_rule(std::string_view name) = 0;

    // Membership spans dimensions. A rule may borrow the board only for
    // the current operation. Legacy worlds and isolated fixtures have none.
    virtual Scoreboard* active_scores() noexcept { return nullptr; }
    virtual const score_events::Roster* score_players() const noexcept { return nullptr; }
    virtual void report_score(ScoreNotice) {}
    // A command left a state that no save takes, and was undone (state_ward.hpp).
    virtual void state_refused(const std::string& /*why*/) {}
    ScoreWatch score_watch{};
    // The light at a position as the tick sees it: the most of its block
    // light and sky light, from the blocks at the end of the previous tick
    // (gameplay/light.hpp), in every phase.
    virtual std::uint8_t light(BlockPos pos) = 0;
    // The sky light alone, and the block light alone, from the same light.
    virtual std::uint8_t sky_light(BlockPos pos) = 0;
    virtual std::uint8_t block_light(BlockPos pos) = 0;
    // Spawner candidates can cross the active column boundary. Require
    // a previous light sample and a stable neighborhood before testing
    // darkness. Zero alone cannot distinguish darkness from a cold load.
    [[nodiscard]] virtual bool spawn_light_ready(ChunkPos) const { return false; }
    // Whether a player of the level is within 128 blocks of the chunk's
    // center (what fire needs on 1.21.5 and later; presences change only in
    // the command phase).
    virtual bool player_near(ChunkPos chunk) = 0;
    // The non-spectator player of the level nearest to a position, within
    // `range` (gameplay::nearest_player; presences change only in the
    // command phase).
    virtual std::optional<Presence> nearest_player(contracts::Vec3 at, double range) = 0;
    // Where a player of the level is (their presence), if anywhere.
    virtual std::optional<Presence> presence_of(contracts::PlayerKey player) = 0;
    // Whether entities spawned now get their final ids (the serial command
    // phase); otherwise the commit gives them.
    [[nodiscard]] virtual bool final_ids() const noexcept = 0;
    // Whether a chunk's section (from the lowest, 0) holds states that make
    // it random-ticked (ticks_section_randomly), as it is now.
    virtual bool section_ticks_randomly(ChunkPos chunk, std::int32_t section) = 0;
    // Whether a search for states with raw values from `first` to `last` has
    // to read that section. True tells nothing; false says that it has none.
    [[nodiscard]] virtual bool section_may_hold(ChunkPos, std::int32_t /*section*/, std::uint32_t /*first*/, std::uint32_t /*last*/) { return true; }
    // The world's difficulty (contracts::SetDifficulty).
    virtual std::uint8_t difficulty() = 0;
    virtual bool command_blocks() const { return false; }
    virtual bool force_game_mode() const { return false; }
    virtual contracts::HostRules host_rules() const { return {}; }
    virtual contracts::ChunkPos world_spawn_column() const { return {}; }
    // The world border where it lies in this level, at its present size.
    virtual contracts::BorderEdges border() const { return {}; }
    // The same as the world keeps it, unscaled.
    virtual const contracts::WorldBorder& world_border() const {
        static constexpr contracts::WorldBorder open{};
        return open;
    }
    virtual command_cell::Reply run_command_block(BlockPos, const contracts::CommandMemory&, EntityId = {}) { return {}; }
    // The overworld's day time, and the darkening of its sky (0-11) as its
    // last tick computed it (gameplay/sky.hpp).
    struct Sky {
        std::int64_t day_time{};
        std::uint8_t darken{};
        // Follows the interpolated rain level, including the delay
        // between a weather command and actual precipitation.
        bool raining{};
        bool thundering{};
    };
    virtual Sky sky() = 0;
    // Generation of a loaded chunk; nullopt when unloaded. Ordinary
    // simulation phases never change loading state.
    virtual std::optional<contracts::Generation> chunk_generation(ChunkPos chunk) = 0;
    // Raids share the level root and only choose fully resumed columns.
    virtual bool runs_entities(ChunkPos chunk) { return chunk_generation(chunk).has_value(); }
    virtual RaidState* raid_state() { return nullptr; }
    // During one operator fill, borrow only its unloaded interior
    // columns. Validate the entire set before entering any of it.
    // Border access never grants a player subscription or a tick.
    enum class PlacementPass { check, enter, leave };
    virtual bool placement_columns(std::span<const ChunkPos>, PlacementPass, StructureWindow&) { return false; }

    virtual bool has_tick(TickList list, BlockPos pos, BlockType block) = 0;
    // `seq` is the trace sequence of the corresponding tick_scheduled record.
    // The executor assigns the level-wide sub-order in serial order.
    virtual void add_tick(TickList list, BlockPos pos, BlockType block, Tick due, std::int8_t priority,
                          std::uint32_t seq) = 0;
    virtual bool has_block_event(const BlockEvent& event) = 0;
    // Turn-offs of redstone torches (their burnout), kept with the column of
    // `pos` through block changes and reloads (count_turn_offs): forgets the
    // column's turn-offs before `since`, records one at `pos` now with
    // `add`, and returns how many `pos` has.
    virtual std::size_t torch_turn_offs(BlockPos pos, Tick since, bool add) = 0;
    virtual void add_block_event(const BlockEvent& event, std::uint32_t seq) = 0;

    // Pointers stay valid until the current root finishes or the block entity
    // is removed.
    // A source only visits live block listeners in the surrounding
    // 16-block cube, in cell order. No column is loaded by this query.
    [[nodiscard]] virtual std::vector<BlockPos> vibration_listeners(BlockPos) { return {}; }
    // Structure blocks and jigsaw blocks between two corners, in cell order,
    // from loaded columns only.
    [[nodiscard]] virtual std::vector<BlockPos> editor_cells(BlockPos /*low*/, BlockPos /*high*/) { return {}; }
    virtual const BlockEntity* peek_block_entity(BlockPos pos) = 0;
    virtual BlockEntity* block_entity(BlockPos pos) = 0;
    // Block-entity creation order is a level-wide counter, staged like entity ids.
    // Configured placements must preflight the counter before replacing
    // another block. Executors without this contract fail closed.
    [[nodiscard]] virtual bool available_block_entity_order(std::uint64_t = 1) const noexcept { return false; }
    virtual void create_block_entity(BlockPos pos, BlockType kind) = 0;
    virtual void remove_block_entity(BlockPos pos) = 0;

    // Ids of entities whose block position equals `cell`, ascending.
    virtual std::vector<EntityId> entities_in_cell(BlockPos cell) = 0;
    // Ids of entities whose block position lies in the cells from `low` to
    // `high` (inclusive), ascending; nothing from columns not loaded.
    virtual std::vector<EntityId> entities_in_cells(BlockPos low, BlockPos high) = 0;
    // Same bounds and visibility, in any order. The predicate may only
    // read the world. Stop at the limit without collecting the remaining IDs.
    virtual std::size_t count_in_cells(BlockPos low, BlockPos high, std::size_t limit,
                                       const std::function<bool(const Entity&)>& matches) {
        std::size_t count{};
        for (auto id : entities_in_cells(low, high)) {
            if (count == limit) break;
            if (const auto* e = peek_entity(id); e && matches(*e)) ++count;
        }
        return count;
    }
    // False only if the ordinary feet-cell bounds suffice throughout this level.
    [[nodiscard]] virtual bool has_wide_bodies(bool /*dragon_parts*/) const { return true; }
    // False only if no creature of this level is larger than its kind.
    [[nodiscard]] virtual bool has_scaled_bodies() const { return true; }
    // The scale attribute of a creature of this level was raised.
    virtual void scaled_body() {}
    // Same cell bounds, visibility and ID order, restricted to wardens.
    virtual std::vector<EntityId> warden_listeners(BlockPos, BlockPos) = 0;
    // Same cell bounds, visibility and ID order, restricted to boats: every
    // item and orb at rest asks for them in every tick.
    virtual std::vector<EntityId> boats_in_cells(BlockPos low, BlockPos high) {
        auto ids = entities_in_cells(low, high);
        std::erase_if(ids, [&](EntityId id) { return peek_entity(id)->kind != EntityKind::boat; });
        return ids;
    }
    virtual const Entity* peek_entity(EntityId id) = 0;
    // The same for villagers. An executor may keep an index of them.
    virtual std::vector<EntityId> villagers_in_cells(BlockPos low, BlockPos high) {
        auto ids = entities_in_cells(low, high);
        std::erase_if(ids, [this](EntityId id) {
            const auto* e = peek_entity(id);
            return !e || e->kind != EntityKind::villager;
        });
        return ids;
    }
    // At most one line per player in this dimension. A line in a
    // suspended column still reserves its owner until removed.
    [[nodiscard]] virtual EntityId fishing_line(contracts::PlayerKey owner) = 0;
    // Boats and living mounts own their passenger links. Strict mode
    // indexes occupied seats while the oracle reads the carriers.
    [[nodiscard]] virtual EntityId vehicle_of(EntityId) { return {}; }
    virtual void bind_vehicle(EntityId, EntityId) {}
    // A projectile keeps a UUID through column unload and owner rekey.
    // Resolve it only for an actual attribution or separation query.
    [[nodiscard]] const Entity* find_fireball_shooter(circuit::entity::Uuid owner) {
        const auto* actor = find_shooter(owner);
        return actor && projectile_shooter(*actor) ? actor : nullptr;
    }
    // A temporarily suspended guardian reserves its UUID even while no
    // entity can be read from its column. Never create a second copy.
    [[nodiscard]] EntityId reserved_actor(circuit::entity::Uuid owner) {
        return owner == circuit::entity::Uuid{} ? EntityId{} : shooter_id(owner);
    }
    [[nodiscard]] const Entity* find_leash_holder(circuit::entity::Uuid owner) {
        const auto* actor = find_shooter(owner);
        return actor && actor->leash_body() ? actor : nullptr;
    }
    [[nodiscard]] const Entity* find_witch(circuit::entity::Uuid owner) {
        const auto* e = find_shooter(owner);
        return e && e->kind == EntityKind::witch ? e : nullptr;
    }
    [[nodiscard]] const Entity* find_dragon(circuit::entity::Uuid owner) {
        const auto* e = find_shooter(owner);
        return e && e->kind == EntityKind::ender_dragon ? e : nullptr;
    }
    [[nodiscard]] const Entity* find_drowned(circuit::entity::Uuid owner) {
        const auto* e = find_shooter(owner);
        return e && e->kind == EntityKind::drowned ? e : nullptr;
    }
    [[nodiscard]] const Entity* find_archer(circuit::entity::Uuid owner) {
        const auto* e = find_shooter(owner);
        return e && arrow_shooter(*e) ? e : nullptr;
    }
    // Whatever creature or projectile owner still has this identity.
    [[nodiscard]] const Entity* find_actor(circuit::entity::Uuid owner) { return find_shooter(owner); }
    [[nodiscard]] const Entity* find_skeleton(circuit::entity::Uuid owner) {
        const auto* e = find_shooter(owner);
        return e && e->skeleton_family() ? e : nullptr;
    }
    // Pointer stays valid until the current root finishes or the entity moves
    // between chunks or is removed.
    virtual Entity* entity(EntityId id) = 0;
    // Check linked births in this serial root, including the final ID
    // counter and all UUID reservations. Does not assign an identity.
    [[nodiscard]] virtual bool can_spawn_linked(unsigned) const { return false; }
    // Assigns the entity id. Ids are a level-wide counter: executors that run
    // roots in parallel stage the assignment and give out ids in serial order.
    virtual EntityId spawn_entity(const Entity& prototype) = 0;
    // Moving an existing actor into or out of a private record must never
    // release its UUID, forget its scores or allocate a second identity.
    // Whether an entity may take this UUID, and a birth that keeps the one of
    // its prototype.
    [[nodiscard]] virtual bool can_claim(entity::Uuid) const { return false; }
    // Whether a UUID names a player (true) or another entity (false) of this
    // world, and whether an entity refers to known owners in their own roles.
    [[nodiscard]] virtual std::optional<bool> known_player(entity::Uuid) const { return {}; }
    [[nodiscard]] virtual bool can_refer(const Entity&) const { return false; }
    virtual EntityId claim_entity(const Entity&) { throw std::logic_error("claims unavailable"); }
    [[nodiscard]] virtual bool can_transfer(unsigned) const { return false; }
    virtual void park_entity(EntityId) { throw std::logic_error("parking unavailable"); }
    virtual EntityId resume_entity(const Entity&) { throw std::logic_error("return unavailable"); }
    // Precondition: the destination chunk is loaded.
    virtual void relocate_entity(EntityId id, Vec3 position) = 0;
    // Moves an entity of the current level, with everything that rides it,
    // into another one. Precondition: it rides nothing itself, and the
    // destination chunk is loaded there.
    // Gives the old and the new id of each entity that went along.
    using Renamed = std::vector<std::pair<EntityId, EntityId>>;
    virtual Renamed transfer_entity(EntityId, contracts::DimensionId, Vec3) { throw std::logic_error("transfer unavailable"); }
    virtual void remove_entity(EntityId id) = 0;

    // Reserve the column reached by a flying pearl in this level.
    virtual bool hold_pearl(ChunkPos) { return false; }
    // Load the landing search area in this level before reading or
    // changing its terrain. Like a pearl lease this may attach columns.
    virtual bool hold_gateway(ChunkPos) { return false; }
    // Load the column in which the things of a dying or leaving player
    // fall, until the next chunk stage unless another ticket keeps it.
    // A teleport can precede the first ticket of its destination.
    virtual bool hold_drops(ChunkPos) { return false; }
    // A pearl lands its owner in the current level. The position
    // belongs to the start of the flight turn that made contact.
    // Contexts without player travel decline the transfer.
    virtual bool land_pearl(contracts::PlayerKey, contracts::Vec3, contracts::EntityId) { return false; }

    // Player inventories. The command phase uses them freely; a level's
    // other phases only for a root whose region holds the level's random
    // pseudo column (as level_random; a dispenser putting armor on a player),
    // so that one region at a time does, in root order. The reference stays
    // valid until the current root finishes.
    virtual const PlayerInventory* peek_player(contracts::PlayerKey player) = 0;
    virtual PlayerInventory& player(contracts::PlayerKey player) = 0; // created empty when absent
    // Maps: a map's data, a map to change (explore_held_maps), every map's
    // id in order, and a new map's id, the world's next, given to `data` as
    // it is added. The command phase uses them all; a level's other phases
    // only peek_map, add_map and last_map_id, for a root whose region holds
    // the level's random (as level_random; a crafter extending a map).
    virtual const MapData* peek_map(std::int32_t id) = 0;
    virtual MapData* map(std::int32_t id) = 0;
    // Entity roots can update their own frame attachment without
    // obtaining mutable access to the pixels, banners or holders.
    virtual void track_frame(std::int32_t, MapFrame, bool) {}
    // The maps with a holder, by id.
    virtual std::vector<std::int32_t> held_maps() = 0;
    virtual std::int32_t add_map(MapData data) = 0;
    virtual std::int32_t last_map_id() = 0; // -1 before the first
    // The players in the current level, by key (contracts::PlayerPresence).
    virtual std::vector<Presence> presences() = 0;
    // Those of them with their feet in this box.
    virtual std::vector<Presence> presences_between(contracts::Vec3 low, contracts::Vec3 high) {
        auto result = presences();
        std::erase_if(result, [&](const Presence& p) { return !lies_between(p.position, low, high); });
        return result;
    }
    static bool lies_between(contracts::Vec3 p, contracts::Vec3 low, contracts::Vec3 high) noexcept {
        return p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y && p.z >= low.z && p.z <= high.z;
    }
    // The simulation owns the state. Looking up a fight in a dimension
    // without one does not allocate an End level or create a ticket.
    // Like an entity, the level-owned fight is stable within the current
    // serial root, including births, removals and block updates.
    virtual EndFight* end_fight(bool /*initialize*/ = false) { return nullptr; }
    [[nodiscard]] virtual std::uint64_t end_seed() const noexcept { return 0; }
    // Area effects take a snapshot before processing multiple victims.
    // For a lethal hit drop the live entry and its transient command state,
    // keeping the avatar for a later respawn.
    virtual player::Stance player_pose(contracts::PlayerKey) const = 0;
    virtual std::optional<std::uint8_t> raised_shield(contracts::PlayerKey) const { return {}; }
    // An attack that disables a guard also prevents later creatures
    // in this turn from blocking against the same sampled input.
    virtual void disable_guard(contracts::PlayerKey) = 0;
    virtual void remove_dead_player(contracts::PlayerKey) = 0;
    // Move the presence of a live player within this level. Do not
    // create a presence for an offline inventory or change held slots.
    virtual void relocate_player(contracts::PlayerKey, contracts::Vec3) {}
    // A command can transfer a presence across levels without changing
    // the command block's own dimension or the scheduler's active root.
    virtual bool transport_player(const contracts::PlayerTransport&, contracts::DimensionId) { return false; }
    // Scheduled mode changes update target eligibility in the same
    // simulation phase, without moving or reordering the player.
    virtual void spectator_status(contracts::PlayerKey, bool) {}
    // The highest block (not air) of a column of the current level, below the
    // level's floor when it has none; nullopt where the column is not loaded.
    virtual std::optional<std::int32_t> column_top(std::int32_t x, std::int32_t z) = 0;
    // Live rods in an inclusive rectangle of loaded columns. This is a
    // read-only spatial query. The caller decides exposure and priority.
    [[nodiscard]] virtual std::vector<BlockPos> lightning_rods(ChunkPos low, ChunkPos high) const = 0;
    // Bed heads, bells and workstations in loaded columns. The caller
    // chooses a site and checks reservations in the current dimension.
    [[nodiscard]] virtual std::vector<BlockPos> village_sites(ChunkPos, ChunkPos) const { return {}; }

    // Appends a trace record at the next sequence of the current root and
    // returns that sequence.
    virtual std::uint32_t record(TraceKind kind, BlockPos pos, std::uint64_t a = 0, std::uint64_t b = 0,
                                 std::uint64_t c = 0) = 0;

    // Attach the resolved actions to the immediately preceding protection
    // event. Contexts without an observer do not retain a copy.
    virtual void attach_protection(food::Protection) {}
    virtual void cart_path(EntityId, std::vector<CartStep>) {}

    void credit(contracts::PlayerKey player, Criterion fact) {
        if (player == contracts::PlayerKey{} || bundle().rules->id != contracts::portal_rules) return;
        fact.player = player;
        fact.dimension = dimension();
        observe_criterion(std::move(fact));
    }
    // A hit, and a kill with the triggers it brings.
    void attack_credit(contracts::PlayerKey player, Criterion event, bool lethal);
    virtual void observe_criterion(Criterion) {}
    // The work of the players' turn that follows is this player's.
    virtual void player_turn(contracts::PlayerKey) {}
    // The preceding dispensed_equipment cue owns the snapshot.
    virtual void attach_equipment(contracts::DispensedEquipment) {}
    // The one stack accepted by a loot command, including components.
    virtual void attach_loot(contracts::ItemStack) {}

    // The level's random sequence (LevelRandom), where the target versions
    // draw from theirs. Each use records its raw draws (level_random_draw).
    // Uses are serial: the region-parallel runtime runs the roots that use
    // the sequence in one region, in root order.
    double random_double() { return draw([](LevelRandom& r) { return r.next_double(); }); }
    float random_float() { return draw([](LevelRandom& r) { return r.next_float(); }); }
    std::int32_t random_int(std::int32_t bound) { return draw([&](LevelRandom& r) { return r.next_int(bound); }); }
    bool random_boolean() { return draw([](LevelRandom& r) { return r.next_boolean(); }); }
    // Runs f with a sequence of its own in place of the level's: what a new
    // column is born with depends on its place, not on what ran before. Such
    // draws are not draws of the level.
    template <class F>
    void with_random(LevelRandom source, F&& f) {
        struct Lease {
            LevelRandom*& slot;
            LevelRandom* before;
            ~Lease() { slot = before; }
        } lease{borrowed_, borrowed_};
        borrowed_ = &source;
        std::forward<F>(f)();
    }
    // A command can preview yields and resource limits without recording
    // a draw. Only its accepted effect advances the stream via random_draws.
    [[nodiscard]] LevelRandom preview_level_random() { return borrowed_ ? *borrowed_ : level_random(); }
    // Several draws recorded as one use (an explosion's rays, its shuffle).
    template <class F>
    std::invoke_result_t<F, LevelRandom&> random_draws(F&& f) {
        return draw(std::forward<F>(f));
    }
    // The next value of the level's random-tick position generator: v ->
    // 3v + 1013904223 (mod 2^32), from which random ticks take their positions
    // (both official servers, fitted to every pick of farmland layers). Uses
    // are serial as the level random's are; they are not level-random draws.
    std::uint32_t random_tick_pick() {
        auto& v = random_tick_state();
        v = v * 3u + 1013904223u;
        return v;
    }
    // Return the current or initial state without registering a new stream.
    // A caller can then check the precise resources required by a roll
    // before publishing either the objects or the advanced state.
    [[nodiscard]] virtual std::optional<RandomSequence>
    preview_random_sequence(const std::string&, const SequenceIdHash&) const { return std::nullopt; }
    // The random sequence of a namespaced id (random_sequence.hpp; loot
    // tables roll from theirs), started from the world seed when first used.
    // Uses are serial as the level random's are.
    virtual RandomSequence& random_sequence(const std::string& id, const SequenceIdHash& hash) = 0;
    // The sequences named by /random. The command has one set for the
    // whole world, kept with the overworld. Borrowed for the current
    // operation. Isolated fixtures have no sequences.
    struct Sequences {
        std::map<std::string, RandomSequence>* streams{};
        SequenceSettings* settings{}; // of the whole world
        std::int64_t seed{};
    };
    [[nodiscard]] virtual Sequences sequences() noexcept { return {}; }
    // The functions waiting for a game time, or null without that state.
    [[nodiscard]] virtual FunctionSchedule* function_schedule() noexcept { return nullptr; }
    // Whether the menu of the clients may not change the difficulty, or null
    // without that state.
    [[nodiscard]] virtual bool* difficulty_lock() noexcept { return nullptr; }
    // The players' commands that run line by line after this tick's inputs,
    // or null without an interpreter. Empty again when the tick ends.
    [[nodiscard]] virtual std::vector<contracts::RunCommand>* running_commands() noexcept { return nullptr; }
    // The commands of enchantment effects that run after the current turn,
    // or null without an interpreter. Empty again when the tick ends.
    struct EffectCommand {
        std::string text;
        contracts::DimensionId dimension{};
        contracts::BlockPos at{};
    };
    [[nodiscard]] virtual std::vector<EffectCommand>* effect_commands() noexcept { return nullptr; }

protected:
    // A candidate in the current dimension, including temporarily
    // suspended records. The ordinary entity lookup enforces residency.
    virtual EntityId shooter_id(circuit::entity::Uuid) = 0;
    [[nodiscard]] const Entity* find_shooter(circuit::entity::Uuid owner) {
        if (owner == circuit::entity::Uuid{}) return nullptr;
        const auto id = shooter_id(owner);
        if (!id.value) return nullptr;
        const auto* e = peek_entity(id);
        return e && e->id == id && e->uuid == owner && !e->returns ? e : nullptr;
    }

    // The block at a position, as block() returns it, for every read the
    // cursor does not serve. An executor that uses the cursor checks access
    // here and may point the cursor at the position's section.
    virtual BlockState load_block(BlockPos pos) = 0;

    // The cursor: one section of the current level that block() reads
    // without a virtual call. An executor points it at a section it may read
    // and that is loaded and inside the world height, and drops it before the
    // section's view stops describing the section: when a write changes the
    // palette, the bit width or the storage the view borrows, when the column
    // unloads, or when the context's access changes. A write that only
    // changes a packed value in place keeps it valid. Changing the level
    // (enter) drops it. Executors that never point it (the oracle) read every
    // block through load_block.
    void point_cursor(BlockPos in_section, SectionView view) noexcept {
        cursor_ = {in_section.x >> 4, in_section.y >> 4, in_section.z >> 4, view, true};
    }
    void drop_cursor() noexcept { cursor_.valid = false; }
    [[nodiscard]] bool cursor_holds(BlockPos pos) const noexcept {
        return cursor_.valid && (pos.x >> 4) == cursor_.x && (pos.y >> 4) == cursor_.y && (pos.z >> 4) == cursor_.z;
    }

    // The current level's random sequence and random-tick position state.
    virtual LevelRandom& level_random() = 0;
    virtual std::uint32_t& random_tick_state() = 0;
    // Keep the root key stable while switching between command targets.
    void enter(contracts::DimensionId dimension) noexcept {
        dimension_ = dimension;
        shape_ = &bundle_->shape(dimension);
        drop_cursor();
    }

protected:
    // Engines tell what is about to change while a command is being judged.
    void touching(const Entity& now) {
        if (touched_) note_touched(now);
    }
    void touching(contracts::PlayerKey key, const PlayerInventory* now) {
        if (touched_) note_touched(key, now);
    }
    void born(EntityId id) {
        if (touched_) note_born(id);
    }

private:
    void note_touched(const Entity& now);
    void note_touched(contracts::PlayerKey key, const PlayerInventory* now);
    void note_born(EntityId id);

    template <class F>
    std::invoke_result_t<F, LevelRandom&> draw(F&& f) {
        if (borrowed_) return f(*borrowed_);
        auto& random = level_random();
        const auto before = random.draws();
        const auto value = f(random);
        record(TraceKind::level_random_draw, {}, random.draws() - before);
        return value;
    }

    struct Cursor {
        std::int32_t x{}, y{}, z{}; // section coordinates (block coordinates >> 4)
        SectionView view;
        bool valid{};
    };

    Cursor cursor_;
    LevelRandom* borrowed_{};
    const contracts::VersionBundle* bundle_;
    const GameData* data_;
    std::array<std::vector<const recipes::Cooking*>, 3> furnace_recipes_;
    const contracts::WorldShape* shape_;
    contracts::DimensionId dimension_{};
    NeighborUpdater updater_;
    ReplacedBlocks replaced_;
    TouchedState* touched_{};
};

} // namespace circuit::gameplay

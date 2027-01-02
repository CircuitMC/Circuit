// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <bit>
#include <circuit/entity/identity_index.hpp>
#include "projection.hpp"
#include "ticket_levels.hpp"
#include "tracked_map.hpp"
#include "world_store.hpp"
#include "../gameplay/item_travel.hpp"
#include "../gameplay/root_boat.hpp"
#include <circuit/gameplay/rules.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/gameplay/weather.hpp>
#include <circuit/gameplay/light.hpp>
#include <circuit/runtime/strict.hpp>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>

namespace circuit::runtime::detail {
struct BlockProgramState;

using contracts::BlockPos;
using contracts::ChunkPos;
using contracts::DimensionId;
using contracts::EntityId;
using contracts::Phase;
using contracts::PlayerKey;
using contracts::Tick;
using contracts::TickList;
using gameplay::BlockEntity;
using gameplay::BlockEvent;
using gameplay::BlockState;
using gameplay::BlockType;
using gameplay::Entity;
using gameplay::LevelDump;
using gameplay::MapData;
using gameplay::PlayerInventory;
using gameplay::Presence;
using gameplay::WorldDump;

// The column owns the data. Only indices, FIFO order and counters span
// columns. No iteration over a hash table determines a rule's turn.
struct StrictLevel {
    StrictLevel(const contracts::VersionBundle& bundle, const LevelDump& state, const std::atomic<bool>* interrupt = nullptr);
    ColumnStore store;
    // Adjacent sections share a corner, so their coordinates differ in
    // at least one low bit. Keep all eight views when a rule crosses back
    // and forth over a section boundary. Each level borrows its own views.
    struct ReadSection {
        BlockPos section;
        gameplay::SectionView view;
    };
    std::array<ReadSection, 8> recent_sections{};
    ColumnLevels loaded;
    // Until the first arrival or departure, the tick's light source
    // and the live store cover exactly the same columns.
    bool coverage_changed{};
    bool reconcile{true};
    bool tickets_changed{true};
    std::vector<ChunkPos> command_writes;
    std::vector<std::pair<std::uint64_t, BlockPos>> hopper_visits;
    std::vector<ChunkPos> temporary_borders;
    // Columns whose entities started ticking in this tick's chunk stage.
    // The entities already in them take their first turn in the next tick.
    std::set<ChunkPos> raised;
    gameplay::RandomTickOrder random_order;
    std::set<ChunkPos> entity_columns, block_entity_columns;
    // A turn can replace a later block entity. Keep the phase's original
    // positions and root numbers until the next pass, never live pointers.
    std::vector<std::pair<std::uint64_t, BlockPos>> block_entity_order;
    bool block_order_stale{true};
    void update_activity(ChunkPos pos);
    std::unordered_map<EntityId, Entity*> by_id;
    // Only loaded bodies that have finished returning. A move between
    // loaded columns transfers the unique_ptr without moving the body.
    // Forget the slot before the body leaves the level or its column sleeps.
    mutable std::vector<Entity*> present;
    void forget_entity(EntityId id) {
        if (!present.empty()) present[id.value & (present.size() - 1)] = nullptr;
    }
    // Count suspended bodies too. Relocation and a return under a new ID
    // leave both counts unchanged.
    std::size_t wide_bodies{}, dragons{};
    void index_body(const Entity& e, bool add);
    // Set by the first creature larger than its kind and kept until the world
    // is opened again: it only widens searches.
    bool scaled_bodies{};
    std::set<EntityId> pearls; // includes suspended columns, in current ID order
    std::set<EntityId> wardens, villagers; // include suspended columns, filtered by find() on read
    // The list that holds every entity of a kind, if one does.
    [[nodiscard]] std::set<EntityId>* listed(gameplay::EntityKind kind) {
        return kind == gameplay::EntityKind::warden ? &wardens : kind == gameplay::EntityKind::villager ? &villagers : nullptr;
    }
    [[nodiscard]] std::vector<EntityId> in_cells(const std::set<EntityId>& ids, BlockPos low, BlockPos high) const;
    std::map<ChunkPos, std::set<EntityId>> boats; // by column, suspended ones too
    void drop_boat(ChunkPos pos, EntityId id);
    // Enters an entity that is new to this level into the index of its kind
    // and into those of owners and identities. Names an entry that is taken.
    [[nodiscard]] const char* enlist(const Entity& e);
    std::map<PlayerKey, EntityId> lines;
    std::map<EntityId, EntityId> riders;
    std::map<entity::Uuid, EntityId> shooters; // potential projectile owners, including suspended columns
    std::map<PlayerKey, Presence> players;
    auto section_occupants() {
        return [this](contracts::Vec3 at, auto accept) {
            const auto column = contracts::chunk_of(contracts::block_of(at));
            const auto* data = store.payload(column);
            if (!data) return;
            // Only an unloaded column needs its mark before the change.
            if (!store.generation(column)) store.touch(column);
            bool changed{};
            for (const auto& e : data->entities) changed |= accept(*e);
            if (changed) store.touch(column);
        };
    }
    std::deque<BlockEvent> events;
    std::set<BlockEvent> queued;
    std::set<std::tuple<TickList, BlockPos, BlockType, std::uint32_t>> scheduled;
    [[nodiscard]] bool pending(TickList list, BlockPos pos, BlockType type, std::uint32_t target) const;
    std::set<std::pair<BlockPos, BlockType>> drained;
    std::uint64_t next_tick{}, next_block_entity{};
    Tick last_active{};
    gameplay::LevelRandom random;
    std::uint32_t random_tick{};
    std::map<std::string, gameplay::RandomSequence> sequences;

    [[nodiscard]] Entity* resolve(EntityId id) const;
    [[nodiscard]] Entity* find(EntityId id) const {
        if (!present.empty())
            if (auto* e = present[id.value & (present.size() - 1)]; e && e->id == id) return e;
        return resolve(id);
    }
    [[nodiscard]] BlockEntity* find(BlockPos pos);
    [[nodiscard]] bool runs(ChunkPos column, Tick now, bool entities = false) const;
};

// A lazy view of the blocks, immutable throughout a tick. The light solver
// needs at most a one-column halo around a queried column.
class StartLight final : public gameplay::LightWorld {
public:
    StartLight(const contracts::VersionBundle& bundle, DimensionId id, const ColumnStore& live);
    BlockState block(BlockPos pos) const override;
    bool loaded(ChunkPos chunk) const override;
    bool empty(ChunkPos chunk, std::int32_t section) const override;
    void refresh(DimensionId id, const ChangeFeed& changes, const ColumnStore& live);
    const gameplay::LightField& around(ChunkPos chunk);
    void copy(ChunkPos chunk, std::vector<SectionLight>& out);
    [[nodiscard]] std::optional<std::uint32_t> coverage(ChunkPos pos) const {
        return blocks_.light_coverage(pos);
    }
private:
    contracts::WorldShape shape_;
    std::int32_t light_sections_;
    ColumnStore blocks_;
    gameplay::LightField field_;
    std::optional<ChunkPos> last_;
    std::map<ChunkPos, std::vector<std::shared_ptr<const SectionLight>>> packed_;
    void invalidate();
};

class StrictWorld final : public gameplay::RuleContext {
public:
    StrictWorld(const contracts::VersionBundle& bundle, std::uint64_t seed, const EngineOptions& options,
                const WorldDump* initial);
    [[nodiscard]] WorldDump create_bonus_chest(std::int64_t creation_seed);
    [[nodiscard]] CommandPrefix apply_command_prefix(const std::vector<contracts::Command>& commands, const ChangeFeed& changes);
    [[nodiscard]] bool open() const noexcept { return pending.has_value(); }
    [[nodiscard]] const FaultUnit* fault_unit() const noexcept { return failed ? &running_unit : nullptr; }
    [[nodiscard]] bool entity_occupied(entity::Uuid uuid) const { return identities && identities->entity_occupied(uuid); }
    void advance(const std::vector<contracts::Command>& commands, const ChangeFeed& changes);
    [[nodiscard]] StrictLevel& level(DimensionId id) const { return *levels.at(static_cast<std::size_t>(id)); }
    // Every dimension draws from the one set of the server (structloot/levels,
    // commands/seq2). Older rule sets keep one for each dimension.
    [[nodiscard]] StrictLevel& sequence_level() const {
        return bundle().rules->id == contracts::portal_rules ? level(DimensionId::overworld) : active();
    }
    [[nodiscard]] gameplay::RandomSequence sequence_of(const StrictLevel& from, const std::string& id,
                                                       const gameplay::SequenceIdHash& hash) const {
        const auto& streams = from.sequences;
        if (const auto it = streams.find(id); it != streams.end()) return it->second;
        return gameplay::RandomSequence::create(sequence_seed, hash, header.sequence_settings);
    }
    [[nodiscard]] StartLight& light_source(DimensionId id) const;
    [[nodiscard]] std::pair<std::uint8_t, std::uint8_t> sample(DimensionId id, BlockPos pos) const;

    bool full_trace{true};
    std::map<std::pair<DimensionId, EntityId>, Entity> appearances;
    std::map<contracts::OrderKey, gameplay::food::Protection> protections;
    gameplay::CartPaths cart_paths;
    void cart_path(contracts::EntityId id, std::vector<gameplay::CartStep> path) override {
        cart_paths.insert_or_assign(std::pair{dimension(), id}, std::move(path));
    }
    std::vector<gameplay::Criterion> criteria;
    std::map<contracts::OrderKey, contracts::DispensedEquipment> fitted;
    std::map<contracts::OrderKey, contracts::ItemStack> granted;
    std::vector<contracts::TraceRecord> records;
    std::vector<ScoreUpdate> score_updates;
    BlockEffects block_effects;
    std::vector<ScoreRelease> score_releases;
    std::vector<BossUpdate> boss_updates;
    std::vector<StorageUpdate> storage_updates;
    gameplay::StorageWriter store_number{};
    BlockInterpreter block_interpreter{};
    gameplay::WorldGenerator::Handle world_generator{};
    gameplay::EntityLoader load_entity{};
    gameplay::TemplateHost::Handle structure_host{};
    const gameplay::StructurePrograms structure_programs;
    gameplay::PlacementBudget placement_budget{};
    FunctionBudget function_budget{};
    std::vector<PlacementUpdate> placement_updates;
    // The world and level headers at both ends of the last tick, or at its
    // start while one is open. They leave out what the columns, inventories
    // and maps hold; dump() adds it.
    WorldDump previous;
    WorldDump current;
    Published published;
    [[nodiscard]] WorldDump dump() const;
    // With `blocks` the levels are handed out packed and the state has none.
    [[nodiscard]] Snapshot snapshot(decltype(PackedSnapshot::blocks)* blocks = nullptr) const;
    using PackedLevels = std::array<std::shared_ptr<const PackedColumns>, contracts::dimension_count>;
    [[nodiscard]] WorldDump capture(PackedLevels* deferred) const;
    [[nodiscard]] const MapData* saved_map(std::int32_t id) const { return maps.find(id); }
    [[nodiscard]] std::optional<PlayerInventory> saved_player(PlayerKey key) const;
    std::string_view biome_at(DimensionId id, BlockPos pos) const;
    [[nodiscard]] bool has_spawn_costs() const noexcept override {
        const auto* terrain = spatial ? spatial->select(dimension()) : nullptr;
        return terrain && terrain->has_spawn_costs();
    }
    [[nodiscard]] const gameplay::BiomePopulation* biome_population(std::string_view biome) const noexcept override {
        const auto* terrain = spatial ? spatial->select(dimension()) : nullptr;
        return terrain ? terrain->population(biome) : nullptr;
    }
    [[nodiscard]] const gameplay::BiomePopulation::Pool* structure_population(
        BlockPos pos, gameplay::BiomePopulation::Category category) override {
        const auto& source = structure_programs[static_cast<std::size_t>(dimension())];
        const auto cell = contracts::chunk_of(pos);
        if (!source || !active().store.generation(cell)) return nullptr;
        const auto* saved = active().store.record(cell);
        if (!saved) return nullptr;
        return source->saved_population(saved->structures, pos, category,
            [&](contracts::ChunkPos origin) -> const gameplay::ColumnStructures* {
                const auto& store = active().store;
                if (const auto* target = store.record(origin)) return &target->structures;
                const auto& pending = store.pending_structures();
                const auto it = pending.find(origin);
                return it == pending.end() ? nullptr : &it->second.structures();
            }, source->population_needs_floor() && category == gameplay::BiomePopulation::Category::monster &&
               pos.y > INT32_MIN ? block({pos.x,pos.y-1,pos.z}) : gameplay::BlockState{});
    }
    std::optional<BlockPos> dolphin_site(BlockPos pos) const override {
        const auto& source = structure_programs[static_cast<std::size_t>(dimension())];
        if (!source) return {};
        return source->dolphin_site(pos,
            [&](contracts::ChunkPos origin) -> const gameplay::ColumnStructures* {
                const auto& store = active().store;
                if (const auto* target = store.record(origin)) return &target->structures;
                const auto& pending = store.pending_structures();
                const auto it = pending.find(origin);
                return it == pending.end() ? nullptr : &it->second.structures();
            });
    }
    std::optional<gameplay::MapTarget> map_target(BlockPos pos, std::span<const std::string> names, bool unused) const override {
        const auto& source = structure_programs[static_cast<std::size_t>(dimension())];
        if (!source) return {};
        return source->map_target(pos, names, unused,
            [&](contracts::ChunkPos origin) -> const gameplay::ColumnStructures* {
                const auto& store = active().store;
                if (const auto* target = store.record(origin)) return &target->structures;
                const auto& pending = store.pending_structures();
                const auto it = pending.find(origin);
                return it == pending.end() ? nullptr : &it->second.structures();
            });
    }
    bool claim_map_target(const gameplay::MapTarget& target) override {
        const auto& source = structure_programs[static_cast<std::size_t>(dimension())];
        return source && active().store.claim_map_target(bundle(), *source, target);
    }
    std::optional<BlockPos> eye_site(BlockPos pos) const override {
        const auto& source = structure_programs[static_cast<std::size_t>(dimension())];
        if (!source) return {};
        return source->eye_site(pos,
            [&](contracts::ChunkPos origin) -> const gameplay::ColumnStructures* {
                const auto& store = active().store;
                if (const auto* target = store.record(origin)) return &target->structures;
                const auto& pending = store.pending_structures();
                const auto it = pending.find(origin);
                return it == pending.end() ? nullptr : &it->second.structures();
            });
    }
    [[nodiscard]] bool black_cat_site(BlockPos pos) const noexcept override {
        const auto& source = structure_programs[static_cast<std::size_t>(dimension())];
        const auto cell = contracts::chunk_of(pos);
        if (!source || !active().store.generation(cell)) return false;
        const auto* saved = active().store.record(cell);
        return saved && source->black_cat_site(saved->structures, pos);
    }
    [[nodiscard]] const gameplay::BiomeWeather* overworld_weather(std::string_view biome) const noexcept override {
        return spatial ? spatial->weather(biome) : nullptr;
    }
    std::int32_t overworld_sea_level() const noexcept override {
        return spatial ? spatial->sea_level() : bundle().world.min_y + 1;
    }

private:
    StrictLevel& active() const { return level(dimension()); }
    void drop_sections() {
        drop_cursor();
        for (auto& entry : active().recent_sections) entry.view = {};
    }
    void restore(const WorldDump& initial, const std::atomic<bool>* interrupt);
    [[nodiscard]] WorldDump headers() const;
    void publish();
    void root(Phase phase, std::uint64_t index);
    // Names the work of the current root for a report. Each loop over units
    // ends with end_units(), so that later work is not taken for its last one.
    template <class Work>
    void start_unit(Work work) {
        running_unit.level = dimension();
        running_unit.tick = header.time;
        running_unit.work = std::move(work);
        circuit_unit_started(running_unit);
    }
    void end_units() noexcept { running_unit.work = std::monostate{}; }
    struct CommandState {
        explicit CommandState(gameplay::Rng rng) : weather(rng) {}
        gameplay::Rng weather;
        gameplay::Ignitions ignitions;
        gameplay::AvatarPoses poses;
        gameplay::AttackHands hands;
        std::uint64_t next_root{};
        // Each with the level of its login. A later command of the same
        // batch can take the player elsewhere, but not the saved vehicle.
        std::map<PlayerKey, DimensionId> pearl_returns;
        std::vector<gameplay::detail::boats::Stray> strays;
        // The hook can outlive the socket until the level resumes.
        std::set<entity::Uuid> cut_lines;
    };
    void begin_tick(const ChangeFeed& changes);
    void commands(const std::vector<contracts::Command>& inputs, const ChangeFeed& changes);
    [[nodiscard]] BlockProgramState command_program();
    std::uint64_t scheduled_functions();
    void scheduled(TickList list, std::uint64_t index = 0);
    void update_levels(std::span<const gameplay::Ticket> before, bool arriving = false);
    void set_column_levels(ChunkPos, gameplay::ChunkLevels, bool temporary, gameplay::StructureBirth* = nullptr);
    void return_entities();
    void suspend_pearls(PlayerKey);
    void detach_entity(EntityId, bool release_uuid);
    void chunks();
    void random_ticks();
    void block_events();
    // Entries stay in the UUID index while in transit. No command or
    // checkpoint is admitted between the two level phases.
    // The traveller, then the creatures riding it.
    using Party = std::vector<std::unique_ptr<Entity>>;
    std::vector<Party> end_arrivals;
    void tick_entities();
    // One entry of the opening list, then the riders of that body.
    void take_turn(const std::vector<EntityId>& order, std::size_t slot, bool& return_ready);
    void accept_end_arrivals(std::vector<Presence>& later);
    std::vector<std::pair<Party, gameplay::detail::NetherTrip>> nether_arrivals;
    void accept_nether_arrivals(std::vector<Presence>& later);
    void publish_traveller(std::unique_ptr<Entity> item);
    [[nodiscard]] Party take_party(EntityId id, Renamed* renamed = nullptr);
    Renamed transfer_entity(EntityId id, contracts::DimensionId to, contracts::Vec3 at) override;
    // The seated players of a party that arrives in a level whose avatars
    // are still to take their turn go to `later`. They had theirs at home.
    void publish_party(Party party, float turned, std::vector<Presence>* later = nullptr);
    void change_level(EntityId id, bool& return_ready);
    void tick_block_entities();

    Tick now() const override;
    std::string_view biome_at(BlockPos pos) const override;
    const gameplay::WorldGenerator* generator() const noexcept override { return world_generator.get(); }
    const gameplay::EntityLoader* entity_loader() const noexcept override { return load_entity ? &load_entity : nullptr; }
    bool can_claim(entity::Uuid uuid) const override { return identities && identities->can_claim(uuid); }
    std::optional<bool> known_player(entity::Uuid uuid) const override { return identities ? identities->known_player(uuid) : std::nullopt; }
    bool can_refer(const Entity& e) const override { return identities && identities->can_refer(e); }
    EntityId claim_entity(const Entity& prototype) override {
        identities->claim(prototype.uuid);
        const auto id = enter_entity(prototype, true);
        born(id);
        return id;
    }
    const gameplay::TemplateHost* template_host() const noexcept override { return structure_host.get(); }
    contracts::editor::TemplateLibrary* templates() noexcept override { return &structure_library; }
    void state_refused(const std::string& why) override { block_effects.refuse(why); }
    void structure_saved(const std::string& name, contracts::editor::TemplateHandle value) override {
        block_effects.structures.push_back({name, std::move(value)});
    }
    std::vector<BlockPos> editor_cells(BlockPos low, BlockPos high) override;
    std::optional<gameplay::ColumnBiomes> column_biomes(ChunkPos pos) const override;
    void replace_biomes(ChunkPos pos, gameplay::ColumnBiomes biomes) override;
    BlockState load_block(BlockPos pos) override;
    void write_block(BlockPos pos, BlockState state) override;
    std::int32_t game_rule(std::string_view name) override;
    const gameplay::score_events::Roster* score_players() const noexcept override { return &inventories.read(); }
    void report_score(gameplay::ScoreNotice change) override {
        const auto preceding = score_updates.size() + boss_updates.size() +
                               storage_updates.size() + placement_updates.size();
        score_releases.emplace_back(preceding, entity::Uuid{}, std::move(change));
    }
    gameplay::Scoreboard* active_scores() noexcept override {
        return bundle().rules->id == contracts::portal_rules ? &scoreboard : nullptr;
    }
    std::uint8_t light(BlockPos pos) override;
    std::uint8_t sky_light(BlockPos pos) override;
    std::uint8_t block_light(BlockPos pos) override;
    [[nodiscard]] std::int64_t inhabited_time(ChunkPos pos) const override {
        const auto* saved = active().store.record(pos);
        return saved ? saved->inhabited_time : 0;
    }
    [[nodiscard]] bool spawn_light_ready(ChunkPos pos) const override;
    bool player_near(ChunkPos chunk) override;
    std::optional<Presence> nearest_player(contracts::Vec3 pos, double range) override;
    std::optional<Presence> presence_of(PlayerKey player) override;
    bool final_ids() const noexcept override { return true; }
    bool hold_pearl(ChunkPos pos) override;
    bool hold_gateway(ChunkPos pos) override;
    bool hold_drops(ChunkPos pos) override;
    bool section_ticks_randomly(ChunkPos chunk, std::int32_t section) override;
    bool section_may_hold(ChunkPos chunk, std::int32_t section, std::uint32_t first, std::uint32_t last) override;
    std::uint8_t difficulty() override { return header.difficulty; }
    bool command_blocks() const override { return header.command_blocks; }
    bool force_game_mode() const override { return header.forced_modes; }
    contracts::HostRules host_rules() const override { return header.host_rules; }
    contracts::ChunkPos world_spawn_column() const override { return contracts::chunk_of(shared_spawn()); }
    contracts::BorderEdges border() const override { return bundle().rules->id == contracts::portal_rules ? contracts::edges(header.border, dimension()) : contracts::BorderEdges{}; }
    const contracts::WorldBorder& world_border() const override { return header.border; }
    gameplay::command_cell::Reply run_command_block(BlockPos, const contracts::CommandMemory&, EntityId) override;
    Sky sky() override { return {header.day_time, darken, header.weather.rain_visible(), header.weather.thunder_visible()}; }
    std::optional<contracts::Generation> chunk_generation(ChunkPos chunk) override;
    bool runs_entities(ChunkPos chunk) override { return active().runs(chunk, header.time, true); }
    gameplay::RaidState* raid_state() override { return &header.raids; }
    bool placement_columns(std::span<const ChunkPos>, PlacementPass, gameplay::StructureWindow&) override;
    [[nodiscard]] std::uint32_t tick_target(TickList list, BlockPos pos, BlockType& type);
    bool has_tick(TickList list, BlockPos pos, BlockType block) override;
    void add_tick(TickList list, BlockPos pos, BlockType block, Tick due, std::int8_t priority, std::uint32_t) override;
    bool has_block_event(const BlockEvent& e) override { return active().queued.contains(e); }
    std::size_t torch_turn_offs(BlockPos pos, Tick since, bool add) override;
    void add_block_event(const BlockEvent& event, std::uint32_t) override;
    std::vector<BlockPos> vibration_listeners(BlockPos source) override;
    const BlockEntity* peek_block_entity(BlockPos pos) override { return active().find(pos); }
    BlockEntity* block_entity(BlockPos pos) override;
    bool available_block_entity_order(std::uint64_t count = 1) const noexcept override {
        return count <= UINT64_MAX - active().next_block_entity;
    }
    void create_block_entity(BlockPos pos, BlockType kind) override;
    void remove_block_entity(BlockPos pos) override;
    std::vector<EntityId> entities_in_cell(BlockPos cell) override;
    std::vector<EntityId> entities_in_cells(BlockPos low, BlockPos high) override;
    std::size_t count_in_cells(BlockPos low, BlockPos high, std::size_t limit,
                               const std::function<bool(const Entity&)>& matches) override;
    bool has_wide_bodies(bool dragon_parts) const override {
        const auto& lv = active();
        return lv.wide_bodies || lv.scaled_bodies || (dragon_parts && lv.dragons);
    }
    bool has_scaled_bodies() const override { return active().scaled_bodies; }
    void scaled_body() override { active().scaled_bodies = true; }
    std::vector<EntityId> villagers_in_cells(BlockPos low, BlockPos high) override;
    std::vector<EntityId> warden_listeners(BlockPos low, BlockPos high) override;
    std::vector<EntityId> boats_in_cells(BlockPos low, BlockPos high) override;
    const Entity* peek_entity(EntityId id) override { return active().find(id); }
    EntityId vehicle_of(EntityId passenger) override {
        const auto& rides = active().riders;
        const auto it = rides.find(passenger);
        return it == rides.end() ? EntityId{} : it->second;
    }
    void bind_vehicle(EntityId passenger, EntityId vehicle) override {
        auto& rides = active().riders;
        if (!vehicle.value) rides.erase(passenger);
        else if (!rides.emplace(passenger, vehicle).second) throw std::logic_error("duplicate vehicle passenger");
    }
    EntityId fishing_line(PlayerKey owner) override {
        const auto& lines = active().lines;
        const auto it = lines.find(owner);
        return it == lines.end() ? EntityId{} : it->second;
    }
    EntityId shooter_id(circuit::entity::Uuid owner) override {
        const auto& index = active().shooters;
        const auto it = index.find(owner);
        return it == index.end() ? EntityId{} : it->second;
    }
    Entity* entity(EntityId id) override;
    bool can_spawn_linked(unsigned count) const override {
        return identities && identities->can_birth({header.next_entity_id}, count);
    }
    EntityId spawn_entity(const Entity& prototype) override;
    bool can_transfer(unsigned count) const override {
        return identities && count <= UINT64_MAX - header.next_entity_id;
    }
    void park_entity(EntityId id) override { detach_entity(id, false); }
    EntityId resume_entity(const Entity& e) override { return enter_entity(e, true); }
    EntityId enter_entity(const Entity& prototype, bool returning);
    void relocate_entity(EntityId id, contracts::Vec3 position) override;
    void remove_entity(EntityId id) override;
    const PlayerInventory* peek_player(PlayerKey player) override;
    PlayerInventory& player(PlayerKey player) override;
    const MapData* peek_map(std::int32_t id) override;
    MapData* map(std::int32_t id) override;
    void track_frame(std::int32_t id, gameplay::MapFrame frame, bool remove) override;
    std::vector<std::int32_t> held_maps() override;
    std::int32_t add_map(MapData data) override;
    std::int32_t last_map_id() override { return header.last_map_id; }
    std::vector<Presence> presences() override;
    std::vector<Presence> presences_between(contracts::Vec3 low, contracts::Vec3 high) override;
    std::uint64_t end_seed() const noexcept override { return seed; }
    gameplay::EndFight* end_fight(bool initialize = false) override {
        if (dimension() != contracts::DimensionId::the_end || bundle().rules->id != contracts::portal_rules)
            return nullptr;
        if (!header.end_fight && initialize)
            header.end_fight = gameplay::EndFight::initial(std::bit_cast<std::int64_t>(seed));
        return header.end_fight ? &*header.end_fight : nullptr;
    }
    gameplay::player::Stance player_pose(PlayerKey) const override;
    std::optional<std::uint8_t> raised_shield(PlayerKey) const override;
    void disable_guard(PlayerKey) override;
    bool land_pearl(PlayerKey, contracts::Vec3, EntityId) override;
    void remove_dead_player(PlayerKey) override;
    void relocate_player(PlayerKey, contracts::Vec3) override;
    bool transport_player(const contracts::PlayerTransport&, DimensionId) override;
    void spectator_status(PlayerKey, bool) override;
    std::optional<std::int32_t> column_top(std::int32_t x, std::int32_t z) override;
    std::vector<BlockPos> lightning_rods(ChunkPos low, ChunkPos high) const override;
    std::vector<BlockPos> village_sites(ChunkPos low, ChunkPos high) const override;
    void attach_protection(gameplay::food::Protection) override;
    void player_turn(PlayerKey key) override { start_unit(unit::Player{key}); }
    void observe_criterion(gameplay::Criterion fact) override { criteria.push_back(std::move(fact)); }
    void attach_equipment(contracts::DispensedEquipment) override;
    void attach_loot(contracts::ItemStack) override;
    std::uint32_t record(contracts::TraceKind kind, BlockPos pos, std::uint64_t a, std::uint64_t b, std::uint64_t c) override;
    std::optional<gameplay::RandomSequence>
    preview_random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) const override {
        return sequence_of(sequence_level(), id, hash);
    }
    gameplay::RandomSequence& random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) override;
    Sequences sequences() noexcept override {
        return {&level(DimensionId::overworld).sequences, &header.sequence_settings, sequence_seed};
    }
    gameplay::FunctionSchedule* function_schedule() noexcept override {
        return bundle().rules->id == contracts::portal_rules ? &header.schedule : nullptr;
    }
    bool* difficulty_lock() noexcept override {
        return bundle().rules->id == contracts::portal_rules ? &header.difficulty_locked : nullptr;
    }
    std::vector<contracts::RunCommand> running{};
    std::vector<contracts::RunCommand>* running_commands() noexcept override { return block_interpreter ? &running : nullptr; }
    std::vector<EffectCommand> enchanting{};
    std::vector<EffectCommand>* effect_commands() noexcept override { return block_interpreter ? &enchanting : nullptr; }
    gameplay::LevelRandom& level_random() override { return active().random; }
    std::uint32_t& random_tick_state() override { return active().random_tick; }

    const bool live_columns;
    std::optional<gameplay::FlatGrove> grove;
    const gameplay::Terrain::Handle spatial;
    const bool void_start_platform;
    const BlockPos overworld_spawn;
    const float overworld_spawn_angle;
    BlockPos shared_spawn() const noexcept { return header.world_spawn ? header.world_spawn->position : overworld_spawn; }
    float shared_yaw() const noexcept { return header.world_spawn ? header.world_spawn->angle : overworld_spawn_angle; }
    const bool native_plains_habitat;
    const std::string flat_biome;
    const std::int64_t biome_seed;
    const std::uint64_t seed;
    const std::int64_t sequence_seed;
    const std::shared_ptr<const gameplay::GameData> packs;
    std::optional<entity::IdentityIndex> identities;
    std::uint32_t section_turns{}; // changes of a section in this tick
    WorldDump header; // Scalar fields, game rules and immutable global images.
    gameplay::Scoreboard scoreboard;
    gameplay::BossBars bossbars;
    gameplay::CommandStore command_store;
    contracts::editor::TemplateLibrary structure_library;
    std::uint8_t darken{};
    [[nodiscard]] std::uint8_t settled_darkness() const;
    std::array<std::unique_ptr<StrictLevel>, contracts::dimension_count> levels;
    mutable std::array<std::unique_ptr<StartLight>, contracts::dimension_count> lights;
    gameplay::TicketSet tickets;
    TrackedMap<PlayerKey, PlayerInventory> inventories;
    TrackedMap<std::int32_t, MapData> maps;
    Phase phase{};
    DimensionId phase_level{};
    std::uint64_t root_index{};
    std::uint32_t sequence{};
    std::optional<CommandState> pending;
    FaultUnit running_unit;
    bool failed{};
};

} // namespace circuit::runtime::detail

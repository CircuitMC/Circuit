// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/entity/identity_index.hpp>
#include "projection.hpp"
#include "ticket_levels.hpp"
#include "tracked_map.hpp"
#include "world_store.hpp"
#include "../gameplay/item_travel.hpp"
#include <circuit/gameplay/avatars.hpp>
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
    StrictLevel(const contracts::VersionBundle& bundle, const LevelDump& state);
    ColumnStore store;
    ColumnLevels loaded;
    bool reconcile{true};
    bool tickets_changed{true};
    std::vector<ChunkPos> command_writes;
    std::vector<ChunkPos> temporary_borders;
    std::optional<std::vector<ChunkPos>> random_order;
    std::set<ChunkPos> entity_columns, block_entity_columns;
    void update_activity(ChunkPos pos);
    std::unordered_map<EntityId, Entity*> by_id;
    std::set<EntityId> pearls; // includes suspended columns, in current ID order
    std::map<PlayerKey, Presence> players;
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

    [[nodiscard]] Entity* find(EntityId id) const;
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
    [[nodiscard]] CommandPrefix apply_command_prefix(const std::vector<contracts::Command>& commands, const ChangeFeed& changes);
    [[nodiscard]] bool open() const noexcept { return pending.has_value(); }
    [[nodiscard]] bool entity_occupied(entity::Uuid uuid) const { return identities && identities->entity_occupied(uuid); }
    void advance(const std::vector<contracts::Command>& commands, const ChangeFeed& changes);
    [[nodiscard]] StrictLevel& level(DimensionId id) const { return *levels.at(static_cast<std::size_t>(id)); }
    [[nodiscard]] StartLight& light_source(DimensionId id) const;
    [[nodiscard]] std::pair<std::uint8_t, std::uint8_t> sample(DimensionId id, BlockPos pos) const;

    bool full_trace{true};
    std::map<std::pair<DimensionId, EntityId>, Entity> appearances;
    std::vector<contracts::TraceRecord> records;
    std::vector<ScoreUpdate> score_updates;
    std::vector<BossUpdate> boss_updates;
    std::vector<StorageUpdate> storage_updates;
    // The world and level headers at both ends of the last tick, or at its
    // start while one is open. They leave out what the columns, inventories
    // and maps hold; dump() adds it.
    WorldDump previous;
    WorldDump current;
    Published published;
    [[nodiscard]] WorldDump dump() const;
    [[nodiscard]] const MapData* saved_map(std::int32_t id) const { return maps.find(id); }
    [[nodiscard]] std::optional<PlayerInventory> saved_player(PlayerKey key) const;

private:
    StrictLevel& active() const { return level(dimension()); }
    void restore(const WorldDump& initial);
    [[nodiscard]] WorldDump headers() const;
    void publish();
    void root(Phase phase, std::uint64_t index);
    struct CommandState {
        explicit CommandState(gameplay::Rng rng) : weather(rng) {}
        gameplay::Rng weather;
        gameplay::Ignitions ignitions;
        gameplay::AvatarPoses poses;
        gameplay::AttackHands hands;
        std::uint64_t next_root{};
        std::set<PlayerKey> pearl_returns;
    };
    void begin_tick(const ChangeFeed& changes);
    void commands(const std::vector<contracts::Command>& inputs, const ChangeFeed& changes);
    void scheduled(TickList list);
    void update_levels(std::span<const gameplay::Ticket> before, bool arriving = false);
    void return_entities();
    void suspend_pearls(PlayerKey);
    void detach_entity(EntityId, bool release_uuid);
    void chunks();
    void random_ticks();
    void block_events();
    // Entries stay in the UUID index while in transit. No command or
    // checkpoint is admitted between the two level phases.
    std::vector<std::unique_ptr<Entity>> end_arrivals;
    void tick_entities();
    void accept_end_arrivals();
    std::vector<std::pair<std::unique_ptr<Entity>, gameplay::detail::NetherTrip>> nether_arrivals;
    void accept_nether_arrivals();
    void publish_traveller(std::unique_ptr<Entity> item);
    void tick_block_entities();

    Tick now() const override;
    std::string_view biome_at(BlockPos pos) const override;
    BlockState load_block(BlockPos pos) override;
    void write_block(BlockPos pos, BlockState state) override;
    std::int32_t game_rule(std::string_view name) override;
    std::uint8_t light(BlockPos pos) override;
    std::uint8_t sky_light(BlockPos pos) override;
    std::uint8_t block_light(BlockPos pos) override;
    bool player_near(ChunkPos chunk) override;
    std::optional<Presence> nearest_player(contracts::Vec3 pos, double range) override;
    std::optional<Presence> presence_of(PlayerKey player) override;
    bool final_ids() const noexcept override { return true; }
    bool hold_pearl(ChunkPos pos) override;
    bool section_ticks_randomly(ChunkPos chunk, std::int32_t section) override;
    std::uint8_t difficulty() override { return header.difficulty; }
    Sky sky() override { return {header.day_time, darken}; }
    std::optional<contracts::Generation> chunk_generation(ChunkPos chunk) override;
    [[nodiscard]] std::uint32_t tick_target(TickList list, BlockPos pos, BlockType& type);
    bool has_tick(TickList list, BlockPos pos, BlockType block) override;
    void add_tick(TickList list, BlockPos pos, BlockType block, Tick due, std::int8_t priority, std::uint32_t) override;
    bool has_block_event(const BlockEvent& e) override { return active().queued.contains(e); }
    std::size_t torch_turn_offs(BlockPos pos, Tick since, bool add) override;
    void add_block_event(const BlockEvent& event, std::uint32_t) override;
    const BlockEntity* peek_block_entity(BlockPos pos) override { return active().find(pos); }
    BlockEntity* block_entity(BlockPos pos) override;
    bool available_block_entity_order() const noexcept override { return active().next_block_entity != UINT64_MAX; }
    void create_block_entity(BlockPos pos, BlockType kind) override;
    void remove_block_entity(BlockPos pos) override;
    std::vector<EntityId> entities_in_cell(BlockPos cell) override;
    std::vector<EntityId> entities_in_cells(BlockPos low, BlockPos high) override;
    const Entity* peek_entity(EntityId id) override { return active().find(id); }
    Entity* entity(EntityId id) override;
    bool can_spawn_linked(unsigned count) const override {
        return identities && identities->can_birth({header.next_entity_id}, count);
    }
    EntityId spawn_entity(const Entity& prototype) override;
    void relocate_entity(EntityId id, contracts::Vec3 position) override;
    void remove_entity(EntityId id) override;
    const PlayerInventory* peek_player(PlayerKey player) override;
    PlayerInventory& player(PlayerKey player) override;
    const MapData* peek_map(std::int32_t id) override;
    MapData* map(std::int32_t id) override;
    std::vector<std::int32_t> map_ids() override;
    std::int32_t add_map(MapData data) override;
    std::int32_t last_map_id() override { return header.last_map_id; }
    std::vector<Presence> presences() override;
    std::int32_t player_pose(PlayerKey) const override;
    std::optional<std::uint8_t> raised_shield(PlayerKey) const override;
    bool land_pearl(PlayerKey, contracts::Vec3, EntityId) override;
    void remove_dead_player(PlayerKey) override;
    std::optional<std::int32_t> column_top(std::int32_t x, std::int32_t z) override;
    std::uint32_t record(contracts::TraceKind kind, BlockPos pos, std::uint64_t a, std::uint64_t b, std::uint64_t c) override;
    std::optional<gameplay::RandomSequence>
    preview_random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) const override {
        const auto& streams = active().sequences;
        if (const auto it = streams.find(id); it != streams.end()) return it->second;
        return gameplay::RandomSequence::create(sequence_seed, hash, header.sequence_settings);
    }
    gameplay::RandomSequence& random_sequence(const std::string& id, const gameplay::SequenceIdHash& hash) override;
    gameplay::LevelRandom& level_random() override { return active().random; }
    std::uint32_t& random_tick_state() override { return active().random_tick; }

    const bool live_columns;
    std::optional<gameplay::FlatGrove> grove;
    const gameplay::Terrain::Handle spatial;
    const bool void_start_platform;
    const BlockPos overworld_spawn;
    const float overworld_spawn_angle;
    const bool native_plains_habitat;
    const std::string flat_biome;
    const std::int64_t biome_seed;
    const std::uint64_t seed;
    const std::int64_t sequence_seed;
    const std::shared_ptr<const gameplay::GameData> packs;
    std::optional<entity::IdentityIndex> identities;
    WorldDump header; // Scalar fields, game rules and immutable global images.
    gameplay::Scoreboard scoreboard;
    gameplay::BossBars bossbars;
    gameplay::CommandStore command_store;
    std::uint8_t darken{};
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
    bool failed{};
};

} // namespace circuit::runtime::detail

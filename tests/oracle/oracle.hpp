// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/entity/identity_index.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/trace.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/runtime/engine.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/world_types.hpp>
#include "../../src/gameplay/column_access.hpp"
#include "../../src/gameplay/item_travel.hpp"
#include <array>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

// Independent sequential reference executor. It applies every effect
// immediately in the serial phase order, keeps level-wide structures as plain
// global containers, and assigns counters at the moment of use. It shares the
// rule functions with the runtime but none of its storage, ownership, staging
// or commit machinery, and it never invokes a scheduler.
namespace circuit::oracle {

class Oracle {
public:
    // `data`: game data from data packs.
    // `level_random_seed`: the seed of every level's random and of its
    // random-tick position state (the reference harness seeds the overworld's
    // with 0); empty: both derived from `seed`.
    // `sequence_seed`: the world seed random sequences start from (the
    // reference harness's worlds have the seed 0); empty: `seed`.
    Oracle(const contracts::VersionBundle& bundle, std::uint64_t seed, std::shared_ptr<const gameplay::GameData> data = {},
           std::optional<std::int64_t> level_random_seed = {}, std::optional<std::int64_t> sequence_seed = {},
           std::optional<std::int32_t> floor_y = {}, bool live_columns = false,
           std::span<const gameplay::FlatLayer> layers = {}, bool void_platform = false,
           const std::optional<gameplay::FlatTree>& tree = {}, contracts::BlockPos spawn = {}, float heading = 0.f,
           gameplay::Terrain::Handle spatial = {}, bool habitat = false, std::string flat_biome = "minecraft:plains");
    // Continues from a state as dump() gives it. A state the rules never
    // produce (out-of-range values, duplicates, blocks in unknown columns)
    // throws std::invalid_argument naming what is wrong.
    // The level randoms come from the state; `sequence_seed` starts the
    // random sequences first used after it, as in the first constructor.
    Oracle(const contracts::VersionBundle& bundle, std::uint64_t seed, const gameplay::WorldDump& state,
           std::shared_ptr<const gameplay::GameData> data = {}, std::optional<std::int64_t> level_random_seed = {},
           std::optional<std::int64_t> sequence_seed = {},
           std::optional<std::int32_t> floor_y = {}, bool live_columns = false,
           std::span<const gameplay::FlatLayer> layers = {}, bool void_platform = false,
           const std::optional<gameplay::FlatTree>& tree = {}, contracts::BlockPos spawn = {}, float heading = 0.f,
           gameplay::Terrain::Handle spatial = {}, bool habitat = false, std::string flat_biome = "minecraft:plains");
    ~Oracle();
    Oracle(const Oracle&) = delete;
    Oracle& operator=(const Oracle&) = delete;

    [[nodiscard]] runtime::CommandPrefix apply_command_prefix(const std::vector<contracts::Command>& commands);
    [[nodiscard]] bool open() const noexcept { return batch_.has_value(); }
    [[nodiscard]] bool entity_occupied(entity::Uuid uuid) const { return identities_ && identities_->entity_occupied(uuid); }
    // Executes one tick. A capacity failure throws and leaves the oracle unusable.
    void advance(const std::vector<contracts::Command>& commands);
    [[nodiscard]] const auto& appearances() const noexcept { return appearances_; }
    [[nodiscard]] const std::vector<contracts::TraceRecord>& trace() const noexcept { return trace_; }
    [[nodiscard]] gameplay::WorldDump dump() const;
    [[nodiscard]] std::span<const runtime::ScoreUpdate> score_updates() const { return score_updates_; }
    [[nodiscard]] std::span<const runtime::BossUpdate> boss_updates() const { return boss_updates_; }
    [[nodiscard]] std::span<const runtime::StorageUpdate> storage_updates() const { return storage_updates_; }
    [[nodiscard]] contracts::Tick time() const noexcept { return open() ? time_ - 1 : time_; }

private:
    Oracle(const contracts::VersionBundle& bundle, std::uint64_t seed, const gameplay::WorldDump* state,
           std::shared_ptr<const gameplay::GameData> data, std::optional<std::int64_t> level_random_seed,
           std::optional<std::int64_t> sequence_seed, std::optional<std::int32_t> floor_y, bool live_columns,
           std::span<const gameplay::FlatLayer> layers, bool void_platform,
           const std::optional<gameplay::FlatTree>& tree, contracts::BlockPos spawn, float heading,
           gameplay::Terrain::Handle spatial, bool habitat, std::string flat_biome);
    std::optional<entity::IdentityIndex> identities_;
    std::int32_t terrain_base_;
    std::vector<gameplay::BlockState> terrain_;
    bool live_columns_;
    bool void_platform_;
    gameplay::Terrain::Handle spatial_;
    contracts::BlockPos overworld_spawn_;
    float overworld_spawn_angle_;
    bool native_plains_habitat_;
    std::string flat_biome_;
    std::int64_t biome_seed_;
    std::optional<gameplay::FlatGrove> grove_;
    gameplay::FlatDecorations decorations_;
    class Context;
    friend class Context;
    struct ChunkInfo {
        contracts::Generation generation;
        gameplay::ChunkLevel level{};
        gameplay::ChunkLevels levels;
        contracts::Tick saved_at{}; // unloaded: the tick from which its pending ticks wait
        contracts::Tick resumes{};  // loaded: scheduled ticks and block entities run from this tick
        gameplay::ColumnBiomes biomes{};
        std::int64_t inhabited_time{};
    };
    using TickKey = std::pair<contracts::BlockPos, gameplay::BlockType>;
    // One level's state: plain global containers, as the serial order sees them.
    struct Level {
        gameplay::ColumnAccess access;
        std::map<contracts::ChunkPos, ChunkInfo> chunks;
        std::map<contracts::BlockPos, gameplay::BlockState> blocks;
        // Per (chunk, section from the lowest), the states that make it random-ticked.
        std::map<std::pair<contracts::ChunkPos, std::int32_t>, std::uint32_t> random_ticking;
        std::map<contracts::BlockPos, gameplay::BlockEntity> block_entities;
        std::map<contracts::EntityId, gameplay::Entity> entities;
        std::vector<gameplay::ScheduledTick> ticks[2];
        std::map<TickKey, std::set<std::uint32_t>> tick_index[2]; // pending targets per position and kind
        std::set<TickKey> drained;       // block ticks taken for this tick that have not run yet
        std::deque<gameplay::BlockEvent> events;
        std::set<gameplay::BlockEvent> pending_events;
        std::map<contracts::ChunkPos, gameplay::TurnOffs> turn_offs; // by column, as the runtime keeps them
        std::uint64_t next_suborder{};
        std::uint64_t next_block_entity_order{};
        std::map<contracts::PlayerKey, gameplay::Presence> presences;
        contracts::Tick last_active{};
        gameplay::LevelRandom random;
        std::uint32_t random_tick{};
        std::map<std::string, gameplay::RandomSequence> sequences;
        std::uint64_t light_version{}; // changes whenever something light depends on changes
        [[nodiscard]] gameplay::ChunkLevel level(contracts::ChunkPos chunk) const;
        // The chunk's simulation level; none when unloaded.
        [[nodiscard]] std::uint8_t simulation(contracts::ChunkPos chunk) const;
        // Whether a reloaded chunk runs its scheduled ticks and block entities again.
        [[nodiscard]] bool resumed(contracts::ChunkPos chunk, contracts::Tick now) const;
    };

    void apply_levels(contracts::DimensionId level);
    // Light as a tick sees it (gameplay::RuleContext::light), computed from
    // scratch from the blocks at the start of the tick.
    // The most of the block and sky light, or `only` one of them.
    std::uint8_t light(contracts::DimensionId level, contracts::BlockPos pos, std::optional<gameplay::LightKind> only = std::nullopt);
    struct LightSnapshot;
    void run_tick_list(contracts::DimensionId level, contracts::TickList list);
    void run_random_ticks(contracts::DimensionId level);
    void run_block_events(contracts::DimensionId level);
    std::vector<gameplay::Entity> end_arrivals_;
    void run_entities(contracts::DimensionId level);
    void accept_end_arrivals();
    std::vector<std::pair<gameplay::Entity, gameplay::detail::NetherTrip>> nether_arrivals_;
    void find_portal(contracts::DimensionId level, gameplay::detail::PortalSearch& search);
    void accept_nether_arrivals();
    void run_block_entities(contracts::DimensionId level);
    Level& at(contracts::DimensionId level) { return levels_[static_cast<std::size_t>(level)]; }

    const contracts::VersionBundle& bundle_;
    std::uint64_t seed_;
    std::int64_t sequence_seed_;
    std::shared_ptr<const gameplay::GameData> data_;
    contracts::Tick time_{};
    contracts::Tick started_{};
    void restore(const gameplay::WorldDump& state);

    std::map<std::string, std::int32_t> game_rules_;
    gameplay::Scoreboard scoreboard_;
    std::vector<runtime::ScoreUpdate> score_updates_;
    gameplay::BossBars bossbars_;
    gameplay::CommandStore command_store_;
    std::vector<runtime::BossUpdate> boss_updates_;
    std::vector<runtime::StorageUpdate> storage_updates_;
    gameplay::SequenceSettings sequence_settings_; // kept as restored; no command changes them
    std::int64_t day_time_{};
    std::uint8_t difficulty_{};
    std::optional<std::uint8_t> default_game_mode_;
    gameplay::Weather weather_;
    std::uint8_t sky_darken_{}; // as the overworld's last tick computed it
    struct Batch {
        explicit Batch(gameplay::Rng rng) : weather(rng) {}
        gameplay::Rng weather;
        gameplay::AvatarPoses poses;
        gameplay::Ignitions ignitions;
        gameplay::AttackHands hands;
        std::uint64_t roots{};
        std::set<contracts::PlayerKey> pearl_returns;
    };
    void start();
    void suspend_pearls(contracts::PlayerKey);
    void execute(const std::vector<contracts::Command>& commands);
    std::optional<Batch> batch_;
    bool failed_{};
    std::array<Level, contracts::dimension_count> levels_;
    gameplay::TicketSet tickets_;
    std::map<contracts::PlayerKey, gameplay::PlayerInventory> players_;
    std::int32_t last_map_id_{-1};
    std::map<std::int32_t, gameplay::MapData> maps_;
    std::uint64_t next_entity_id_{1};
    std::map<std::pair<contracts::DimensionId, contracts::EntityId>, gameplay::Entity> appearances_;
    std::vector<contracts::TraceRecord> trace_;
    std::array<std::unique_ptr<LightSnapshot>, contracts::dimension_count> light_;
    std::unique_ptr<Context> ctx_;
};

} // namespace circuit::oracle

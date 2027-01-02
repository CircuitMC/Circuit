// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "config.hpp"
#include "../src/server/generator_revision.hpp"
#include "../src/server/server_data.hpp"
#include <circuit/runtime/engine.hpp>
#include <circuit/server/anvil.hpp>
#include <circuit/storage/live_writer.hpp>
#include <array>
#include <cstddef>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace circuit::app {

// The simulation thread owns the directory lock, engine and command queue.
// Startup and shutdown publish column generations. Each tick logs its input before
// advancing, including empty ticks. Exports replay the log without saving.
// A helper thread opens each saved generation again like a start would. Only
// one that opened may replace the last good one and end the log behind it.
class World {
public:
    // The checkpoint decodes, but a start cannot use its state.
    struct RefusedCheckpoint : std::invalid_argument {
        using std::invalid_argument::invalid_argument;
    };
    static constexpr std::size_t command_capacity = 65536;
    // prepare resolves and validates the world like play but defers
    // publication until the server has bound its listener and calls start.
    enum class Open { play, existing, prepare };
    World(const Config& config, Open mode);
    // An embedded owner may supply data that outlives this world.
    World(const Config& config, const server::ServerData& data, Open mode);
    [[nodiscard]] std::shared_ptr<const server::ServerData> loaded_data() const { return loaded_; }
    // Reading the files takes no world snapshot. Invoke the returned
    // operation once, on this owner between published ticks.
    using PreparePacks = std::function<storage::Status(std::shared_ptr<const server::ServerData>)>;
    using ApplyPacks = std::function<storage::Status(std::uint64_t, const PreparePacks&)>;
    [[nodiscard]] std::future<ApplyPacks> prepare_reload(const std::vector<std::string>& selection, bool starting = false);
    [[nodiscard]] storage::Status reload(const std::vector<std::string>& selection, std::uint64_t next_ticket,
                                          const PreparePacks& prepare = {});
    // Packs of the world's folder that a player turned off.
    [[nodiscard]] const std::vector<std::string>& disabled_packs() const noexcept { return disabled_packs_; }
    // Like the constructor. If the state of the current checkpoint is
    // refused, it opens the last good generation and replays the log.
    [[nodiscard]] static World open(const Config& config, Open mode, const server::ServerData* data = nullptr);
    void start();
    runtime::Engine& engine() { return *engine_; }
    // Startup view for sessions before queued ticket cleanup takes effect.
    [[nodiscard]] gameplay::WorldDump session_state() const;
    contracts::CommandQueue& commands() { return commands_; }
    [[nodiscard]] std::uint32_t next_ticket() const { return ticket_; }
    [[nodiscard]] const std::string& flat_biome() const { return config_.flat_biome; }
    [[nodiscard]] bool void_preset() const { return config_.void_preset.has_value(); }
    // Fixed when the world is made or imported, and hard for good.
    [[nodiscard]] bool hardcore() const noexcept { return config_.host_rules.hardcore; }
    [[nodiscard]] std::uint8_t difficulty() const noexcept { return config_.difficulty; }
    [[nodiscard]] bool stored_biomes() const noexcept { return stored_biomes_; }
    [[nodiscard]] gameplay::BiomeField::Handle biomes() const { return terrain_ ? terrain_->biomes() : nullptr; }
    [[nodiscard]] server::GeneratorRevision generator_revision() const noexcept { return revision_; }
    [[nodiscard]] std::int64_t seed() const { return static_cast<std::int64_t>(config_.seed); }
    [[nodiscard]] std::int64_t hashed_seed() const;
    // Final once the world has started.
    [[nodiscard]] const contracts::HostRules& host_rules() const { return config_.host_rules; }
    [[nodiscard]] float spawn_angle() const { return shared_home_ ? shared_home_->angle : spawn_angle_; }
    [[nodiscard]] contracts::Vec3 spawn() const {
        if (shared_home_) {
            const auto p = shared_home_->position;
            return {p.x + .5, static_cast<double>(p.y), p.z + .5};
        }
        return {spawn_.x + .5, spawn_.y + 1., spawn_.z + .5};
    }
    [[nodiscard]] bool entity_occupied(protocol::Uuid uuid) const;
    // During a freeze, readers keep the last closed tick. An early
    // relocation is different. Its only consumer is the command receipt,
    // and the next operation on the world must close the tick.
    [[nodiscard]] const runtime::Engine& read_engine() const {
        if (has_open_tick() && !baseline_) throw std::logic_error("awaiting the relocation tick");
        return baseline_ ? *baseline_ : *engine_;
    }
    [[nodiscard]] bool has_open_tick() const { return committed_ != 0; }
    // The structure in a file of this world, or null.
    [[nodiscard]] contracts::editor::TemplateHandle template_file(std::string_view name) const;
    [[nodiscard]] std::size_t pending_commands() const { return committed_ + staged_.size() + commands_.size(); }
    struct AppliedCommands {
        std::vector<contracts::Command> admitted;
        runtime::CommandPrefix receipt;
    };
    // Inject player turns only if they can run now. Do not queue them
    // behind commands deferred to the next ordinary advance.
    [[nodiscard]] bool can_tick_frozen_players() const;
    // Process only an eligible group while the player clock is frozen.
    // A returned group was executed and, if persistent, synced. As for
    // advance(), discard the world after an execution or storage failure.
    [[nodiscard]] std::optional<AppliedCommands> apply_frozen(std::uint64_t next_ticket);
    // The session must verify the ticket pairs and player identities
    // after prepare_tick. This consumes at most one complete group.
    [[nodiscard]] std::optional<AppliedCommands> apply_teleports(std::uint64_t next_ticket, bool operator_commands = false);
    // If requested, return the complete input, including tickets the world
    // adds after draining the queue. It is available even if execution throws.
    void advance(std::vector<contracts::Command>* admitted = nullptr);
    // Set once a call above threw from inside the simulation: the tick, the
    // unit at fault and the error. The input is in the log already.
    [[nodiscard]] const std::optional<std::string>& fault() const noexcept { return fault_; }
    // Call once after a live tick. Only the exact scheduled boundary
    // publishes a checkpoint. Earlier column writes are advisory.
    using ForcedSaves = std::array<bool, contracts::dimension_count>;
    void save_if_due(std::uint64_t next_ticket, ForcedSaves selection);
    void save_if_due(std::uint64_t next_ticket, bool save_forced_chunks) {
        save_if_due(next_ticket, ForcedSaves{save_forced_chunks, true, true});
    }
    // The serving loop never waits for a previous save. A manual request
    // waits in the console until poll_save reports that the writer is idle.
    void remember_forced(ForcedSaves selection);
    // With `switch_log` the commands in the queue become the first group of
    // the new log format if the next tick begins with them.
    void request_save(std::uint64_t next_ticket, ForcedSaves selection, bool switch_log = false);
    [[nodiscard]] bool poll_save();
    // A shutdown checkpoint is terminal. Its ticket list can differ from the live one.
    enum class SavePoint { checkpoint, shutdown };
    void save(std::uint64_t next_ticket, SavePoint point, ForcedSaves selection);
    // Existing callers only select the Overworld's list.
    void save(std::uint64_t next_ticket, SavePoint point = SavePoint::checkpoint, bool save_forced_chunks = true) {
        save(next_ticket, point, ForcedSaves{save_forced_chunks, true, true});
    }
    // The last finished check of a saved generation, if any. Each is also
    // reported on the error stream if it failed.
    [[nodiscard]] const std::optional<storage::GenerationReport>& checked() const noexcept { return checked_; }
    // Waits for a running check. The serving loop never does.
    void finish_check();
    // Answers, when set, whether a check may take the memory of a second world.
    // For tests; set it only while no check runs.
    static inline std::function<bool()> room_for_check{};
    // What a start with these settings demands of a saved generation. The
    // data has to outlive the check when `loaded` is null.
    [[nodiscard]] static storage::MakeGenerationCheck generation_check(const Config& config, const server::ServerData& data,
                                                                       std::shared_ptr<const server::ServerData> loaded = {}) {
        return generation_check(config, data, std::move(loaded), {}, {});
    }
    server::anvil::ExportReport export_to(const std::filesystem::path& target,
                                           std::optional<contracts::PlayerKey> local_player = {}) const;

private:
    World(const Config& config, Open mode, const server::ServerData* data, std::string_view refused = {});
    // Opens a generation that was read already, without a directory.
    struct Probe {};
    World(Probe, const Config& config, const server::ServerData& data);
    // Everything that decides what a spatial terrain is.
    struct Recipe {
        std::string preset;
        std::uint64_t seed{};
        bool definitions{}, staged{}, cached{};
        gameplay::ClimateTies ties{};
        server::GeneratorRevision revision{};
        bool operator==(const Recipe&) const = default;
    };
    [[nodiscard]] std::expected<gameplay::Terrain::Handle, std::string> read_terrain(Recipe recipe);
    // The immutable generators of a live world. A check that arrives at the
    // same settings uses them instead of compiling them again.
    struct Generators {
        std::uint64_t seed{};
        Recipe recipe;
        gameplay::Terrain::Handle terrain;
        gameplay::StructureSettings structures;
        gameplay::FlatLayers layers;
        std::string biome;
        server::GeneratorRevision revision{};
        gameplay::StructurePrograms programs;
        gameplay::WorldGenerator::Handle generator;
        gameplay::TemplateHost::Handle templates;
        std::optional<std::int32_t> surface;
        std::string preset;
        std::optional<gameplay::FlatTree> tree;
    };
    [[nodiscard]] std::shared_ptr<const Generators> generators() const;
    void recover_selection(const std::string& fingerprint);
    storage::Status install_packs(Config settings, std::shared_ptr<const server::ServerData> next,
                                  std::shared_ptr<const Generators> shared, std::uint64_t next_ticket,
                                  const PreparePacks& prepare, bool starting = false);
    void adopt_packs();
    // During a start the world that was read back takes the place of the one
    // in memory. Set and read only while no check runs.
    struct Handover {
        bool wanted{};
        std::unique_ptr<runtime::Engine> engine;
    };
    static storage::MakeGenerationCheck generation_check(const Config& config, const server::ServerData& data,
                                                         std::shared_ptr<const server::ServerData> loaded,
                                                         std::shared_ptr<const Generators> shared,
                                                         std::shared_ptr<Handover> handover);
    void report_checks();
    void finish_save();
    [[nodiscard]] bool activation_waits();
    [[nodiscard]] bool saves_first(std::uint64_t next_ticket, bool running);
    void saved(storage::LiveWriter::Result result);
    storage::LiveWriter::Snapshot snapshot() const;
    void select_forced(ForcedSaves selection, std::span<const gameplay::Ticket> tickets);
    enum class FrozenBatch { defer, stage, apply };
    [[nodiscard]] FrozenBatch frozen_batch() const;
    AppliedCommands apply_staged(std::uint64_t next_ticket, bool frozen);
    void select_data(gameplay::ClimateTies ties, bool stage_structures);
    std::expected<gameplay::Terrain::Handle, std::string> recover_terrain(const storage::Checkpoint& header);
    std::expected<gameplay::StructureProgram::Handle, std::string> recover_structures(const storage::Checkpoint&);
    void update_metadata(std::uint64_t next_ticket);
    void restore(storage::Recovery& recovery, bool play);
    void replay(const storage::Recovery& recovery, bool play);
    std::vector<std::pair<contracts::CommandBody, contracts::DimensionId>> startup_commands(const gameplay::WorldDump& state);
    template <class Run> auto execute(Run run);
    void select_structures(std::string_view fingerprint);
    runtime::EngineOptions options() const;
    std::optional<storage::FlatColumns> column_template() const;

    Config config_;
    std::vector<std::string> disabled_packs_{};
    const Config launch_; // as given: a restart starts from the same
    const contracts::VersionBundle& bundle_;
    std::shared_ptr<const server::ServerData> loaded_;
    std::optional<gameplay::FlatTree> flat_tree_{};
    const server::ServerData* data_;
    bool prepared_{}, creating_{};
    storage::PosixFilesystem fs_;
    std::unique_ptr<storage::WorldDirectory> directory_;
    std::unique_ptr<storage::LiveWriter> writer_;
    std::uint64_t saving_tick_{};
    std::unique_ptr<runtime::Engine> engine_;
    std::map<std::string, std::vector<std::byte>> extras_;
    contracts::CommandQueue commands_;
    contracts::BlockPos spawn_;
    float spawn_angle_{};
    bool independent_spawn_{};
    // World generation has already processed the bonus chest option.
    // A missing chest on recovery may simply mean it has been taken.
    bool bonus_chest_{};
    gameplay::StructureSettings structures_{};
    gameplay::StructurePrograms programs_{};
    server::GeneratorRevision revision_{};
    // Shared by every engine of this world, made with the first one.
    mutable gameplay::WorldGenerator::Handle generator_{};
    mutable gameplay::TemplateHost::Handle template_host_{};
    void keep_templates(const std::vector<runtime::SavedStructure>&);
    // Of the last replayed tick. Its files may be missing: they are written
    // after the tick, and every earlier tick was followed by another one.
    std::vector<runtime::SavedStructure> replayed_saves_;
    std::string density_preset_;
    gameplay::Terrain::Handle terrain_;
    std::optional<std::int32_t> surface_;
    bool stored_biomes_{};
    std::uint32_t ticket_{1000};
    // Preserve the original generator origin across commands and log replay.
    std::optional<contracts::SetWorldSpawn> shared_home_{};
    contracts::ChunkPos start_column_{};
    std::optional<std::int32_t> scheduled_radius_{};
    std::int32_t spawn_chunk_radius_{}; // rebuilt from the recovered rules at startup
    bool typed_{true}, stopped_{}, changed_columns_{}, saved_first_{};
    // Last selected 1.21.4 ticket lists for a clean shutdown.
    std::array<std::vector<gameplay::Ticket>, contracts::dimension_count> saved_forced_;
    runtime::ChunkLifecycle lifecycle_{runtime::ChunkLifecycle::live};
    // Work removed from commands_ still counts against its capacity.
    std::vector<contracts::Command> staged_;
    std::size_t committed_{};
    bool deferred_{};
    std::unique_ptr<runtime::Engine> baseline_;
    // The last logged input, if the simulation cannot execute it. start()
    // keeps it on disk before the first save drops it from the history.
    struct Rejected {
        storage::Checkpoint base;
        contracts::TickInput input;
        std::uint64_t end{};
        std::string reason;
    };
    std::optional<Rejected> rejected_;
    std::optional<std::string> fault_;
    bool fell_back_{}, probe_{};
    Recipe recipe_; // of terrain_
    data::DataPacks::TagReads generator_tags_;
    std::shared_ptr<const Generators> shared_;
    const std::atomic<bool>* interrupt_{};
    std::optional<storage::GenerationReport> checked_;
};

[[nodiscard]] std::shared_ptr<const server::ServerData> load_world_data(const Config& config);
void check_export_paths(const std::filesystem::path& world, const std::filesystem::path& target);
server::anvil::ImportReport import_from(const Config& config, const server::ServerData& data,
                                        const std::filesystem::path& source, bool substitute,
                                        bool activate_spawners = false, bool activate_mobs = false,
                                        std::optional<contracts::PlayerKey> local_player = {});
} // namespace circuit::app

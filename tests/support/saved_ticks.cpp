// SPDX-License-Identifier: AGPL-3.0-only
// A server may save after any tick and must open again what it saved. Test
// programs that link this file (with the --wrap options in xmake.lua) check
// that for the worlds of all their cases: every engine from the factories
// of the runtime and of the oracle is wrapped, and after a tick its dump
// must encode, decode to the same state and restore. The case fails when
// one does not, whatever else it checks.
//
// CIRCUIT_SAVED_TICKS=n checks each n-th tick of an engine, and the first
// ones; 0 checks none.
// CIRCUIT_DISTURBED_TICKS=n is a search, not a check of the gate: after each
// n-th tick of the runtime, and after its last one, copies of the world meet
// each of the disturbances of disturbances.hpp. The runtime and the oracle
// must run them without an exception and agree at the end.
// CIRCUIT_DISTURBANCE=text selects those whose names contain the text.
#include "../oracle/oracle_engine.hpp"
#include "check.hpp"
#include "disturbances.hpp"
#include "saved_ticks.hpp"
#include <algorithm>
#include <circuit/runtime/strict.hpp>
#include <fstream>
#include <iterator>

namespace circuit::test {
storage::Checkpoint round_trip(const storage::Checkpoint& saved) {
    constexpr storage::CheckpointOptions options{.compression_level = 0};
    const auto bytes = storage::encode_checkpoint(saved, options);
    auto opened = storage::decode_checkpoint(bytes, {.expected_entity_namespace = saved.state.entity_namespace});
    if (!opened) throw std::runtime_error("decode: " + opened.error());
    if (*opened != saved)
        throw std::runtime_error("decoded another state: " + gameplay::first_difference(saved.state, opened->state).substr(0, 600));
    if (storage::encode_checkpoint(*opened, options) != bytes) throw std::runtime_error("noncanonical checkpoint");
    return std::move(*opened);
}
} // namespace circuit::test

namespace circuit::runtime {
EngineFactory real_strict() asm("__real__ZN7circuit7runtime21strict_engine_factoryEv");
EngineFactory real_server() asm("__real__ZN7circuit7runtime21server_engine_factoryEv");
EngineFactory real_oracle() asm("__real__ZN7circuit6oracle21oracle_engine_factoryEv");
EngineFactory checked_strict() asm("__wrap__ZN7circuit7runtime21strict_engine_factoryEv");
EngineFactory checked_server() asm("__wrap__ZN7circuit7runtime21server_engine_factoryEv");
EngineFactory checked_oracle() asm("__wrap__ZN7circuit6oracle21oracle_engine_factoryEv");

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay;

std::uint64_t setting(const char* variable, std::uint64_t otherwise) {
    const char* text = std::getenv(variable);
    return text && *text ? std::stoull(text) : otherwise;
}
std::uint64_t interval() {
    static const auto value = setting("CIRCUIT_SAVED_TICKS", 1);
    return value;
}
std::uint64_t disturbed() {
    static const auto value = setting("CIRCUIT_DISTURBED_TICKS", 0);
    return value;
}

std::string difference(const WorldDump& a, const WorldDump& b) { return first_difference(a, b).substr(0, 600); }

class SavedTicks final : public Engine {
public:
    SavedTicks(std::unique_ptr<Engine> engine, EngineFactory make, bool search, const VersionBundle& bundle,
               std::uint64_t seed, const EngineOptions& options)
        : engine_(std::move(engine)), make_(std::move(make)), bundle_(bundle), options_(options), seed_(seed), search_(search) {}
    ~SavedTicks() override {
        if (!(disturbed() && search_ && ticks_ && ticks_ % disturbed() && alive_ && event_.empty())) return;
        // A case with subjects opens many engines: search it by name only.
        if (!subject_.empty() && !std::getenv("CIRCUIT_DISTURBANCE")) return;
        // The case may already be busy with its next subject.
        const auto later = test::fault_subject(subject_);
        disturb();
        test::fault_subject(later);
    }
    // This engine runs the copy that `name` happens to.
    void meets(std::string name) { event_ = std::move(name); }

    std::uint64_t checkpoints() const { return checkpoints_; }

    void advance(const std::vector<Command>& commands) override {
        alive_ = false;
        engine_->advance(commands);
        alive_ = true;
        const auto n = ticks_++;
        if (interval() && ((n < 4 && spacing_ == 1) || n % std::max(event_.empty() ? interval() : 5, spacing_) == 0)) check();
        if (disturbed() && search_ && event_.empty() && ticks_ % disturbed() == 0) disturb();
    }
    CommandPrefix apply_command_prefix(const std::vector<Command>& commands) override {
        return engine_->apply_command_prefix(commands);
    }

    bool entity_occupied(entity::Uuid uuid) const override { return engine_->entity_occupied(uuid); }
    Tick time() const override { return engine_->time(); }
    const std::vector<TraceRecord>& trace() const override { return engine_->trace(); }
    WorldDump dump() const override { return engine_->dump(); }
    std::optional<DragonBar> dragon_bar() const override { return engine_->dragon_bar(); }
    const RaidState* raids() const override { return engine_->raids(); }
    Globals globals() const override { return engine_->globals(); }
    ScoreSnapshot score_snapshot() const override { return engine_->score_snapshot(); }
    std::span<const ScoreUpdate> score_updates() const override { return engine_->score_updates(); }
    const BlockEffects& block_effects() const override { return engine_->block_effects(); }
    std::span<const ScoreRelease> score_releases() const override { return engine_->score_releases(); }
    BossSnapshot boss_snapshot() const override { return engine_->boss_snapshot(); }
    std::span<const BossUpdate> boss_updates() const override { return engine_->boss_updates(); }
    StorageSnapshot storage_snapshot() const override { return engine_->storage_snapshot(); }
    std::span<const StorageUpdate> storage_updates() const override { return engine_->storage_updates(); }
    std::span<const PlacementUpdate> placement_updates() const override { return engine_->placement_updates(); }
    const MapData* map(std::int32_t id) const override { return engine_->map(id); }
    const ChangeFeed& changes() const override { return engine_->changes(); }
    const std::vector<TraceRecord>& events() const override { return engine_->events(); }
    const PersistenceChanges& persistence() const override { return engine_->persistence(); }
    CloseWork close_work() const override { return engine_->close_work(); }
    const std::vector<ChunkKey>& light_candidates() const override { return engine_->light_candidates(); }
    std::optional<ColumnStructures> structure_index(ChunkKey key) const override { return engine_->structure_index(key); }
    const StructureProgram* structure_program(DimensionId level) const override { return engine_->structure_program(level); }
    const StructureOrigins& structure_origins(DimensionId level) const override { return engine_->structure_origins(level); }
    void find_place(DimensionId level, gameplay::places::Search& search) const override { engine_->find_place(level, search); }
    std::optional<ColumnSnapshot> column(ChunkKey key) const override { return engine_->column(key); }
    std::optional<ColumnSnapshot> column_light(ChunkKey key) const override { return engine_->column_light(key); }
    std::optional<std::uint32_t> generation(ChunkKey key) const override { return engine_->generation(key); }
    std::optional<Motion> piston_motion_at_start(DimensionId level, BlockPos pos) const override {
        return engine_->piston_motion_at_start(level, pos);
    }
    Result<BlockState> block(DimensionId level, BlockPos pos) const override { return engine_->block(level, pos); }
    std::string_view biome_at(DimensionId level, BlockPos pos) const override { return engine_->biome_at(level, pos); }
    const BiomeWeather* overworld_weather(std::string_view biome) const override { return engine_->overworld_weather(biome); }
    std::optional<std::int32_t> overworld_sea_level() const override { return engine_->overworld_sea_level(); }
    Result<std::optional<BlockEntity>> block_entity(DimensionId level, BlockPos pos) const override {
        return engine_->block_entity(level, pos);
    }
    std::optional<PlayerInventory> player(PlayerKey key) const override { return engine_->player(key); }
    std::vector<std::string> sequence_names() const override { return engine_->sequence_names(); }
    std::optional<RandomSequence> random_sequence(const std::string& id, const SequenceIdHash& hash) const override {
        return engine_->random_sequence(id, hash);
    }
    std::vector<std::string> scheduled_functions() const override { return engine_->scheduled_functions(); }
    std::span<const Criterion> criteria() const override { return engine_->criteria(); }
    std::span<const CartStep> cart_path(DimensionId level, EntityId id) const override { return engine_->cart_path(level, id); }
    const food::Protection* death_protection(OrderKey key) const override { return engine_->death_protection(key); }
    const DispensedEquipment* dispensed_equipment(OrderKey key) const override { return engine_->dispensed_equipment(key); }
    const ItemStack* granted_item(OrderKey key) const override { return engine_->granted_item(key); }
    const FaultUnit* fault_unit() const noexcept override { return engine_->fault_unit(); }
    contracts::editor::TemplateLibrary structure_templates() const override { return engine_->structure_templates(); }
    std::optional<Entity> appearance(DimensionId level, EntityId id) const override { return engine_->appearance(level, id); }
    std::optional<Entity> entity(DimensionId level, EntityId id) const override { return engine_->entity(level, id); }
    std::pair<std::uint8_t, std::uint8_t> light(DimensionId level, BlockPos pos) const override { return engine_->light(level, pos); }
    std::optional<std::vector<const Entity*>> entities_near(DimensionId level, BlockPos center,
                                                            std::uint8_t radius) const override {
        return engine_->entities_near(level, center, radius);
    }
    bool visit_loaded_entities(DimensionId level, const std::function<void(const Entity&)>& visit) const override {
        return engine_->visit_loaded_entities(level, visit);
    }

private:
    void check() const {
        const char* stage = "dump";
        try {
            storage::Checkpoint saved{std::string(bundle_.id), std::string(bundle_.rules->id), seed_, engine_->dump(), {}};
            // Reopening costs time for every cell: 28 seconds for 529 columns of
            // 128 filled layers in a debug build. Large worlds get few checks.
            std::size_t columns = 0;
            for (const auto& level : saved.state.levels) columns += level.chunks.size();
            spacing_ = columns > 256 ? columns * 4 : 1;
            stage = "checkpoint";
            const auto opened = test::round_trip(saved);
            ++checkpoints_;
            stage = "restore";
            if (const auto now = make_(bundle_, seed_, options_, &opened.state)->dump(); now != saved.state)
                fault(stage, "another state: " + difference(saved.state, now));
        } catch (const std::exception& e) {
            fault(stage, e.what());
        }
    }
    void fault(std::string_view stage, std::string_view reason) const {
        test::note_fault(std::format("{} of a saved world{}{}: {}", stage, event_.empty() ? "" : " after ", event_, reason),
                         std::format("after tick {} of {}", engine_->time(), bundle_.id));
    }
public:
    void disturb(const std::vector<test::Disturbance>& events = test::disturbances(),
                 const char* only = std::getenv("CIRCUIT_DISTURBANCE")) const {
        const auto opening = engine_->dump();
        if (bundle_.rules->id != portal_rules || !opening.entity_namespace) return;
        for (const auto& event : events) {
            if (only && event.name.find(only) == std::string_view::npos) continue;
            auto start = opening;
            if (event.prepare) event.prepare(start);
            const auto place = std::format("from tick {} of {}", start.time, bundle_.id);
            std::string_view who = "the runtime";
            try {
                SavedTicks copy(make_(bundle_, seed_, options_, &start), make_, true, bundle_, seed_, options_);
                copy.meets(std::string(event.name));
                who = "the oracle";
                const auto oracle = real_oracle()(bundle_, seed_, options_, &start);
                for (unsigned n = 0; n < event.ticks; ++n) {
                    std::vector<Command> commands;
                    if (!n) event.start(start, commands);
                    else if (event.later) event.later(start, n, commands);
                    who = "the runtime";
                    copy.advance(commands);
                    who = "the oracle";
                    oracle->advance(commands);
                }
                if (const auto a = copy.dump(), b = oracle->dump(); a != b)
                    test::note_fault(std::format("after {}: the runtime and the oracle differ: {}", event.name, difference(a, b)), place);
            } catch (const std::exception& e) {
                test::note_fault(std::format("after {}: {} throws: {}", event.name, who, e.what()), place);
            }
        }
    }

private:
    std::unique_ptr<Engine> engine_;
    EngineFactory make_;
    const VersionBundle bundle_;
    EngineOptions options_;
    std::uint64_t seed_, ticks_{};
    mutable std::uint64_t spacing_{1}, checkpoints_{};
    bool search_, alive_{true};
    std::string event_{}; // what a disturbed copy met
    std::string subject_{test::fault_subject()};
};

CIRCUIT_TEST("disturbances check both weather states of the same world") {
    const auto& b = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    int trials = 0;
    const std::vector<test::Disturbance> events{{"weather", [&](const WorldDump&, std::vector<Command>&) { ++trials; }, {}, 1}};
    const auto make = real_strict();
    for (bool raining : {false, true}) {
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = entity::Uuid{7, 9};
        state.weather.raining = raining;
        SavedTicks world(make(b, 7, {}, &state), make, true, b, 7, {});
        world.disturb(events, nullptr);
    }
    test::require(trials == 2, "neither weather state suppresses the other");
}

CIRCUIT_TEST("sampled v12 ticks pass the checkpoint codec on both releases") {
    if (!interval()) return;
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto make = real_strict();
        SavedTicks world(make(bundle, 17, {}, nullptr), make, true, bundle, 17, {});
        world.advance({});
        test::require(!world.dump().entity_namespace && world.checkpoints() == 1, "round-trip the legacy checkpoint");
    }
}

EngineFactory checked(EngineFactory make, bool named, std::uint64_t every = interval(), std::uint64_t search = disturbed()) {
    // The search for disturbances works without the check of every tick.
    if (!every && !search) return make;
    return [make = std::move(make), named](const VersionBundle& bundle, std::uint64_t seed, const EngineOptions& options,
                                           const WorldDump* state) -> std::unique_ptr<Engine> {
        return std::make_unique<SavedTicks>(make(bundle, seed, options, state), make, named, bundle, seed, options);
    };
}
} // namespace

// Only the runtime starts the optional differential disturbance search.
EngineFactory checked_strict() { return checked(real_strict(), true); }
EngineFactory checked_server() { return checked(real_server(), true); }
EngineFactory checked_oracle() { return checked(real_oracle(), false); }
} // namespace circuit::runtime

CIRCUIT_TEST("the search for disturbances does not need the check of every saved tick") {
    using namespace circuit::runtime;
    const auto plain = real_strict();
    const auto wrapped = [&](std::uint64_t every, std::uint64_t search) {
        return checked(plain, true, every, search).target_type() != plain.target_type();
    };
    circuit::test::require(!wrapped(0, 0) && wrapped(1, 0) && wrapped(0, 1) && wrapped(1, 1), "either setting wraps the engines");
}

CIRCUIT_TEST("the wrapped engine answers every query of an engine") {
    const auto count = [](const char* path, std::string_view what) {
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + path);
        const std::string text{std::istreambuf_iterator<char>(file), {}};
        std::size_t n = 0;
        for (auto at = text.find(what); at != text.npos; at = text.find(what, at + 1)) ++n;
        return n;
    };
    // The second text also finds itself here.
    circuit::test::require(count("/include/circuit/runtime/engine.hpp", "virtual ") + 1 ==
                               count("/tests/support/saved_ticks.cpp", " override {"),
                           "forward the new member of runtime::Engine in tests/support/saved_ticks.cpp");
}

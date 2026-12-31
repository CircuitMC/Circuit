// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <format>

namespace circuit::test {
namespace {
constexpr auto level = DimensionId::overworld;
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};

// Keep two uninterrupted histories and restart a third from the bytes
// written after every turn, including the turn before a decision.
struct Village {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> strict, reference, resumed;
    Admissions admit;
    static constexpr auto seed = 41;

    explicit Village(const char* version) : bundle(**BundleRegistry::select_for_replay(version, portal_rules)) {
        WorldDump initial;
        initial.entity_namespace = entity::Uuid{161, 83};
        initial.next_entity_id = 1;
        initial.time = 300;
        options.overworld_floor_y = 63;
        open(initial);
        tick({ticket(11, {}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              SetGameRule{"doDaylightCycle", 0}, SetGameRule{"mobGriefing", 0}, SetDifficulty{2}, SetDayTime{6000}});
    }

    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, seed, options, &state);
        reference = oracle::oracle_engine_factory()(bundle, seed, options, &state);
        resumed = runtime::strict_engine_factory()(bundle, seed, options, &state);
    }
    auto bytes(const WorldDump& state) const {
        return storage::encode_checkpoint({std::string(bundle.id), std::string(portal_rules), seed, state, {}},
                                          {.compression_level = 0});
    }
    void tick(std::vector<CommandBody> input = {}) {
        const auto commands = admit(std::move(input));
        strict->advance(commands);
        const auto state = strict->dump();
        const auto saved = bytes(state);
        for (auto* engine : {reference.get(), resumed.get()}) {
            engine->advance(commands);
            const auto other = engine->dump();
            require(state == other && digest(state) == digest(other) && saved == bytes(other) &&
                    strict->trace() == engine->trace() && strict->events() == engine->events() &&
                    strict->changes() == engine->changes() && strict->persistence() == engine->persistence(),
                    std::format("{} {} at tick {}", bundle.id, engine == reference.get() ? "oracle" : "restart", state.time));
        }
        const auto back = storage::decode_checkpoint(saved, {.expected_entity_namespace = state.entity_namespace});
        require(back && back->state == state, back ? "checkpoint changed the village" : back.error());
        resumed = runtime::strict_engine_factory()(bundle, seed, options, &back->state);
        require(resumed->dump() == state, "the restored world includes the same creatures");
    }
    VillageState mind(unsigned id = 1) const { return strict->entity(level, {id}).value().resident(); }
    BlockState block(std::string_view name) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(registry::block(id).default_state);
    }
};

void bed(std::vector<CommandBody>& build, BlockPos head) {
    for (bool top : {true, false})
        build.push_back(place(top ? head : head.relative(Direction::west),
            registry_block("red_bed", {{"facing","east"}, {"occupied","false"}, {"part",top ? "head" : "foot"}})));
}

CIRCUIT_TEST("villagers resume the next workstation search after five unreachable jobs") {
    for (const auto* version : versions) {
        Village h(version);
        constexpr BlockPos desk{7,64,14};
        std::vector<CommandBody> build;
        for (int x = 1; x <= 13; ++x) for (int z = 0; z < 4; ++z) for (int y = 64; y <= 65; ++y)
            build.push_back(place({x,y,z}, y == 64 && z == 1 && x % 2 == 0 ? h.block("loom") : blocks::stone()));
        build.push_back(place(desk, blocks::composter()));
        build.push_back(SpawnResident{.position = {7.5,64.,5.5}});
        h.tick(std::move(build));
        h.tick();
        require(h.mind().skipped_jobs == 5 && !h.mind().potential_job, "the closed looms took the first round");
        for (int i = 0; i < 40 && !h.mind().potential_job; ++i) h.tick();
        require(h.mind().potential_job == VillageSite{level, desk} && !h.mind().skipped_jobs,
                "the next round reached the composter");
        for (int i = 0; i < 120 && !h.mind().work; ++i) h.tick();
        require(h.mind().work == VillageSite{level, desk} && h.mind().profile.data.job == Profession::farmer,
                "the claim became a profession");
    }
}

CIRCUIT_TEST("villagers resume a trip home and keep the worker separate from the replacement ticket") {
    for (const auto* version : versions) {
        Village h(version);
        constexpr BlockPos desk{3,64,8}, home{11,64,8}, bell{13,64,8};
        SpawnResident farmer{.position = {4.5,64.,8.5}};
        farmer.profile.data.job = Profession::farmer;
        farmer.history.home = VillageSite{level, home};
        farmer.history.meeting = VillageSite{level, bell};
        farmer.history.work = VillageSite{level, desk};
        std::vector<CommandBody> build{place(desk, blocks::composter()), place(bell, h.block("bell"))};
        bed(build, home);
        build.push_back(farmer);
        h.tick(std::move(build));
        h.tick({place(desk, blocks::air()), place(desk, blocks::composter()),
                place(bell.relative(Direction::east), blocks::redstone_block())});
        require(h.mind().returning_home && h.mind().released_work && h.mind().work == farmer.history.work,
                "the bell and the loss of the ticket both survive the turn");
        h.tick({SpawnResident{.position = {2.5,64.,8.5}}});
        for (int i = 0; i < 120 && (h.mind().returning_home || !h.mind(2).work); ++i) h.tick();
        require(!h.mind().returning_home && h.strict->entity(level, {1})->position.x > 9.5 &&
                h.mind().work == farmer.history.work && h.mind(2).work == farmer.history.work,
                "the first worker reached home and the second claimed the new composter");
        h.tick({SetDayTime{13000}});
        for (int i = 0; i < 20 && !h.mind().sleeping; ++i) h.tick();
        require(h.mind().sleeping && h.mind().last_slept, "asleep at the remembered bed");
        h.tick({SetDayTime{100}});
        require(!h.mind().sleeping && h.mind().last_woken, "awake after the night");
        h.tick({place(home, blocks::air()), place(bell, blocks::air())});
        h.tick();
        require(h.mind().home && h.mind().meeting, "both memories survive the morning");
        h.tick({SetDayTime{13000}});
        require(!h.mind().home && h.mind().meeting, "only the missing bed is forgotten at night");
    }
}
CIRCUIT_TEST("villagers resume gossip and call a single golem while calm") {
    for (const auto* version : versions) {
        Village h(version);
        std::vector<CommandBody> group{SetDayTime{11000}};
        for (int i = 0; i < 5; ++i) {
            SpawnResident speaker{.position = {5.5+i,64.,8.5}};
            speaker.history.last_slept = 1;
            if (!i) speaker.history.gossips.push_back({{1,9}, GossipType::major_negative, 90});
            group.push_back(speaker);
        }
        h.tick(std::move(group));
        auto before = h.strict->dump();
        before.time = 1400;
        for (auto& e : before.level(level).entities) e.tick_count = 1390;
        h.open(before);
        for (int i = 0; i < 15; ++i) h.tick();
        const auto after = h.strict->dump();
        require(h.mind(2).gossips == std::vector<VillageGossip>{{{1,9}, GossipType::major_negative, 80}},
                "the listener heard the story once");
        require(std::ranges::count(after.overworld().entities, EntityKind::iron_golem, &Entity::kind) == 1 &&
                h.mind().golem_delay && h.mind(5).golem_delay, "one protector and a shared wait");
    }
}

CIRCUIT_TEST("villagers resume panic after the threat leaves") {
    for (const auto* version : versions) for (auto kind : {GroundSpecies::vindicator, GroundSpecies::zoglin, GroundSpecies::illusioner}) {
        Village h(version);
        const double distance = kind == GroundSpecies::illusioner ? 11.3 : 9.3;
        SpawnGroundMob danger{.species = kind, .position = {2.5+distance,64.,8.5}, .no_ai = true, .persistent = true};
        danger.equipment = EquipmentProfile::initial(kind);
        // The escape route crosses the west edge of the starting chunk.
        h.tick({ticket(12, {-1,0}, 0), SetDayTime{18000}, SpawnResident{.position = {2.5,64.,8.5}}, danger});
        for (int i = 0; i < 15 && !h.mind().panic; ++i) h.tick();
        require(h.mind().panic, "a visible threat started a flight");
        h.tick({RemoveEntity{{2}}});
        require(!h.strict->entity(level, {2}) && h.mind().panic, "the resident still remembers the danger");
        for (int i = 0; i < 25 && h.mind().panic; ++i) h.tick();
        require(!h.mind().panic, "the wait ended across restarts");
    }
}
} // namespace
} // namespace circuit::test

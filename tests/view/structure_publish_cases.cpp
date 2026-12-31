// SPDX-License-Identifier: AGPL-3.0-only
// What a tick reports about structure records: the column that carries one,
// and the level when the origins of columns not yet generated change.
#include "../support/jigsaw_socket.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/runtime/strict_world.hpp"
#include "../../src/server/structure_program.hpp"
#include <circuit/gameplay/game_data.hpp>
#include "../support/mine_loot.hpp"
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <format>
#include <map>
#include <random>
#include <set>

namespace {
using namespace circuit::test;
using circuit::runtime::changes_between;
using circuit::runtime::persistence_between;
using circuit::runtime::detail::ColumnStore;
using circuit::runtime::detail::Published;
constexpr auto surface = DimensionId::overworld;
constexpr ChunkPos origin{-20, -12}; // the mine of seed zero

circuit::runtime::EngineOptions mines(const VersionBundle& bundle) {
    DensityPack pack;
    pack.files["data/minecraft/worldgen/structure/mineshaft.json"] = R"({
        "type":"minecraft:mineshaft","biomes":["minecraft:plains"],"step":"underground_structures",
        "spawn_overrides":{},"terrain_adaptation":"none","mineshaft_type":"normal"})";
    pack.files["data/minecraft/worldgen/structure_set/mineshafts.json"] = R"({
        "structures":[{"structure":"minecraft:mineshaft","weight":1}],
        "placement":{"type":"minecraft:random_spread","frequency_reduction_method":"legacy_type_3",
                     "frequency":0.004,"spacing":1,"separation":0,"salt":0}})";
    pack.save();
    const auto data = jigsaw::load(bundle, pack);
    const std::vector<std::string> sets{"minecraft:mineshafts"};
    circuit::runtime::EngineOptions options;
    options.flat_layers = {{"minecraft:stone", 128}};
    options.data = mine_loot();
    options.structure_programs[0] =
        circuit::server::flat_structure_program(bundle, 0, data, jigsaw::plain, 64, sets, options.flat_layers).value();
    return options;
}

WorldDump fresh() {
    WorldDump state;
    state.next_entity_id = 1;
    state.entity_namespace = circuit::entity::Uuid{101, 59};
    return state;
}

template <class F>
bool refused(F operation) {
    try { operation(); }
    catch (const std::logic_error& e) { return std::string_view(e.what()).contains("missed dirty mark"); }
    return false;
}

CIRCUIT_TEST("a generated chest cart requires the same table as a restored cart") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto options = mines(bundle);
        options.data.reset();
        const auto state = fresh();
        Admissions admit;
        const auto input = admit({AddTicket{1, {-21, -15}, 0, TicketType::unknown, 33}});
        for (const auto& make : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            bool missing = false;
            try {
                auto engine = make(bundle, 0, options, &state);
                engine->advance(input);
            } catch (const std::exception& e) { missing = std::string_view(e.what()).contains("loot"); }
            require(missing, "cannot install a cart without its loot table");
        }
    }
}

CIRCUIT_TEST("columns with structures come and go with their origins published") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto options = mines(bundle);
        auto before = fresh();
        std::unique_ptr<circuit::runtime::Engine> strict, oracle;
        const auto open = [&] {
            strict = circuit::runtime::strict_engine_factory()(bundle, 0, options, &before);
            oracle = circuit::oracle::oracle_engine_factory()(bundle, 0, options, &before);
        };
        open();
        before = strict->dump();
        Admissions admit;
        std::mt19937 random(9);
        std::map<std::uint32_t, ChunkPos> held;
        std::size_t levels = 0, waiting = 0, resumed = 0, returned = 0;
        for (int tick = 0; tick < 32; ++tick) {
            std::vector<CommandBody> bodies;
            if (random() % 3) {
                const ChunkPos at{origin.x + static_cast<int>(random() % 4) - 1, origin.z + static_cast<int>(random() % 4) - 1};
                const auto id = static_cast<std::uint32_t>(tick + 1);
                held.emplace(id, at);
                bodies.push_back(AddTicket{id, at, 0, TicketType::unknown, 33});
            }
            if (held.size() > 3) {
                const auto it = std::next(held.begin(), static_cast<std::ptrdiff_t>(random() % held.size()));
                bodies.push_back(RemoveTicket{it->first});
                held.erase(it);
            }
            const auto commands = admit(std::move(bodies));
            strict->advance(commands);
            oracle->advance(commands);
            const auto after = strict->dump();
            require(after == oracle->dump(), "state: " + first_difference(after, oracle->dump()));
            require(strict->trace() == oracle->trace(), "trace");
            require(strict->changes() == changes_between(before, after) && strict->changes() == oracle->changes(), "change feed");
            require(strict->persistence() == persistence_between(before, after) &&
                    strict->persistence() == oracle->persistence(), "persistence marks");
            const auto& old = before.level(surface);
            const auto& now = after.level(surface);
            if (old.pending_structures != now.pending_structures) {
                require(std::ranges::contains(strict->persistence().levels, surface), "changed origins mark their level");
                ++levels;
            }
            for (const auto& [pos, entry] : old.pending_structures) resumed += !now.pending_structures.contains(pos);
            waiting += now.pending_structures.size();
            returned += of_kind(strict->trace(), TraceKind::entity_loaded).size();
            before = after;
            if (tick % 16 == 15) {
                open();
                require(strict->dump() == before, "restart");
            }
        }
        require(levels && waiting && resumed && std::ranges::any_of(before.level(surface).chunks, [](const auto& c) {
                    return static_cast<bool>(c.structures); }),
                std::format("levels {} waiting {} resumed {} returned {}", levels, waiting, resumed, returned));
    }
}

CIRCUIT_TEST("a structure record changed without its dirty mark is caught") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto options = mines(bundle);
    const auto empty = fresh();
    auto run = circuit::runtime::strict_engine_factory()(bundle, 0, options, &empty);
    Admissions admit;
    run->advance(admit({AddTicket{1, origin, 0, TicketType::unknown, 33}}));
    const auto loaded = run->dump();
    run->advance(admit({RemoveTicket{1}}));
    const auto unloaded = run->dump();
    for (const auto* state : {&loaded, &unloaded}) {
        const auto& level = state->level(surface);
        const auto it = std::ranges::find(level.chunks, origin, &LevelDump::Chunk::pos);
        require(it != level.chunks.end() && it->structures &&
                (it->level != circuit::gameplay::ChunkLevel::unloaded) == (state == &loaded), "a mine in its column");
        const auto edit = [&](bool audit, bool mark) {
            ColumnStore store(bundle.shape(surface), level);
            store.track(state->time, audit);
            if (mark) store.touch(origin);
            const_cast<LevelDump::Chunk*>(store.record(origin))->structures = {};
            Published out;
            store.begin_tick();
            store.publish(state->time, out);
            return out.dirty.columns.size() == 1 && out.feed.chunks.size() == 1;
        };
        require(edit(true, true) && edit(false, true), "a marked record is published");
        require(!edit(false, false), "an unmarked record is lost without the audit");
        require(refused([&] { (void)edit(true, false); }), "the audit refuses an unmarked record");
    }
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <stdexcept>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

CIRCUIT_TEST("view and hand queries keep their order in a player WAL and cannot enter an older history") {
    const PlayerUseItem ray{{7, 19}, 36, {0.5, 1.62, -3}, 0, 0, 5, false, {}, true};
    const PlayerUseAnimal hand{{7, 19}, {1}, 1, true};
    const Path root("/view-input");
    const circuit::entity::Uuid ns{61, 59};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, identity_rules, (*BundleRegistry::select_for_simulation(id))->rules->id}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            WorldDump state;
            const auto uuid = persistent_rules(rules) ? std::optional{ns} : std::nullopt;
            if (uuid) {
                state.entity_namespace = ns;
                state.next_entity_id = 1;
            }
            const TickInput sequence{1, {{1, SetDayTime{5}}, {2, ray}, {3, hand}, {4, SetDayTime{9}}}};
            MemoryFilesystem fs;
            const auto directory = [&](MemoryFilesystem& disk) {
                return storage::WorldDirectory(disk, root, id, std::string(rules), uuid);
            };
            auto writer = directory(fs);
            writer.checkpoint({id, std::string(rules), 7, state, {}}).value();
            writer.checkpoint_columns({id, std::string(rules), 7, state, {}}).value();
            const auto segment = root / storage::segment_name(0, 2);
            const auto header = fs.read_file(segment).value();
            const auto count = fs.operations();
            for (const auto& factory : {circuit::oracle::oracle_engine_factory(), runtime::strict_engine_factory(),
                                        runtime::server_engine_factory()}) {
                const auto engine = factory(bundle, 7, {}, &state);
                engine->advance({{1, SetDayTime{10}}});
                const auto before = engine->dump();
                const auto trace = engine->trace();
                const auto events = engine->events();
                const auto reject = [&](CommandBody body) {
                    bool refused = false;
                    try { engine->advance({{2, SetDayTime{20}}, {3, body}}); }
                    catch (const std::invalid_argument&) { refused = true; }
                    require(refused && engine->time() == 1 && engine->dump() == before && engine->trace() == trace &&
                            engine->events() == events, "refuse before the first effect");
                };
                auto bad = ray;
                bad.hit = BlockHit{};
                reject(bad);
                reject(PlayerUseAnimal{hand.player, hand.target, 2, true});
                if (rules != player_rules) reject(ray);
                if (rules != player_rules) reject(hand);
                engine->advance({{2, SetDayTime{20}}});
                require(engine->time() == 2, "the first supported input still executes");
            }
            if (rules != player_rules) {
                for (const CommandBody& body : {CommandBody{ray}, CommandBody{hand}})
                    require(!writer.append({1, {{1, SetDayTime{5}}, {2, body}}}, true) && !writer.last_tick() &&
                            fs.operations() == count && fs.read_file(segment) == header, "reject before writing any input");
                continue;
            }
            require(header.at(7) == std::byte{18}, "v14 WAL");
            writer.append(sequence, true).value();
            const auto full = fs.read_file(segment).value();
            auto disk = fs.crashed();
            auto reader = directory(disk);
            const auto recovered = reader.recover().value().value();
            require(recovered.inputs == std::vector{sequence} && !reader.append({2, {}}, true) && disk.read_file(segment) == full,
                    "recover exactly one batch without rewriting the journal");
        }
    }
}

} // namespace

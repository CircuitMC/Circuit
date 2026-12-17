// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <stdexcept>
#include <zlib.h>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

constexpr circuit::entity::Uuid ns{61, 59};
std::array<CommandBody, 5> reserved() {
    PlayerUse use;
    use.slot = hotbar_first;
    use.player = {7, 19};
    use.wear_stream = 0;
    return {SpawnAnimal{AnimalSpecies::cow, {0, 1, 0}}, use, PlayerBreak{{7, 19}, {}, true, hotbar_first, false, 123},
            SetBlock{{}, 0, std::nullopt, true}, SetBlock{{}, 0, Generation{0}, true}};
}

WorldDump empty_state() {
    WorldDump state;
    state.entity_namespace = ns;
    state.next_entity_id = 1;
    return state;
}

CIRCUIT_TEST("reserved inputs are refused before admission or any effects of their batch") {
    CommandQueue q(8, 17);
    require(q.admit(SetDayTime{3}) == 17, "ordinary admission");
    for (const auto& body : reserved()) {
        require(q.admit(body) == std::unexpected(ErrorCode::unsupported) && q.size() == 1 && q.next_admission() == 18,
                "an unsupported input consumes no admission");
    }
    require(q.admit(SetBlock{{}, 0, Generation{0}}) == 18 && q.drain().size() == 2, "direct set remains admissible");
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        for (const auto& factory : {circuit::oracle::oracle_engine_factory(), runtime::strict_engine_factory(),
                                    runtime::server_engine_factory()}) {
            const auto state = empty_state();
            const auto engine = factory(bundle, 7, {}, &state);
            engine->advance({{1, SetDayTime{10}}});
            const auto before = engine->dump();
            const auto trace = engine->trace();
            const auto events = engine->events();
            for (const auto& body : reserved()) {
                bool refused = false;
                try { engine->advance({{2, SetDayTime{20}}, {3, body}}); }
                catch (const std::invalid_argument&) { refused = true; }
                require(refused && engine->time() == 1 && engine->dump() == before && engine->trace() == trace &&
                        engine->events() == events, "reject the entire batch before time or identity reservations change");
            }
            engine->advance({{2, SetDayTime{20}}});
            require(engine->time() == 2, "preflight refusal does not poison a later supported tick");
        }
    }
}

void frame(std::vector<std::byte>& wal, const TickInput& input) {
    const auto bytes = encode_tick_input(input);
    const auto size = static_cast<std::uint32_t>(bytes.size());
    const auto crc = static_cast<std::uint32_t>(::crc32(0L, reinterpret_cast<const Bytef*>(bytes.data()), size));
    for (const auto value : {size, crc})
        for (unsigned shift = 0; shift < 32; shift += 8)
            wal.push_back(static_cast<std::byte>((value >> shift) & 255));
    wal.insert(wal.end(), bytes.begin(), bytes.end());
}

CIRCUIT_TEST("reserved WAL inputs cannot be appended or recovered as supported history") {
    const Path root("/history");
    const TickInput active{1, {{1, SetBlock{{}, 0, Generation{0}}}}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, identity_rules, (*BundleRegistry::select_for_simulation(id))->rules->id}) {
            MemoryFilesystem fs;
            const auto uuid = persistent_rules(rules) ? std::optional{ns} : std::nullopt;
            const auto state = uuid ? empty_state() : WorldDump{};
            storage::WorldDirectory world(fs, root, id, std::string(rules), uuid);
            world.checkpoint({id, std::string(rules), 7, state, {}}).value();
            const auto segment = root / storage::segment_name(0, 1);
            const auto header = fs.read_file(segment).value();
            require(header.at(7) == static_cast<std::byte>(rules == player_rules ? 18 : 17), "history format");
            const auto operations = fs.operations();
            for (const auto& body : reserved())
                require(!world.append({1, {{1, SetDayTime{50}}, {2, body}}}, true) && !world.last_tick() &&
                        fs.operations() == operations && fs.read_file(segment) == header, "reject before writing any command");
            world.append(active, true).value();
            for (const auto& body : reserved()) {
                auto crash = fs.crashed();
                auto& file = *crash.bytes(segment);
                frame(file, {2, {{2, SetDayTime{300}}, {3, body}}});
                const auto complete = file;
                storage::WorldDirectory reader(crash, root, id, std::string(rules), uuid);
                const auto attempt = reader.recover();
                require(!attempt && attempt.error().contains(rules == player_rules ? "unsupported command" : "undecodable record"),
                        "a complete record cannot be discarded as a torn tail");
                require(!reader.append({2, {}}, true) && file == complete, "preserve failed recovery for diagnosis");
                file.pop_back();
                const auto recovered = reader.recover().value().value();
                require(recovered.inputs == std::vector{active} && !recovered.notes.empty(), "actual torn suffix preserves prior inputs");
            }
        }
    }
}
} // namespace

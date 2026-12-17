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
std::array<CommandBody, 8> extensions() {
    PlayerUse use;
    use.slot = hotbar_first;
    use.player = {7, 19};
    use.wear_stream = 0;
    return {SpawnAnimal{AnimalSpecies::cow, {0, 1, 0}}, use, PlayerBreak{{7, 19}, {}, true, hotbar_first, false, 123},
            SetBlock{{}, 0, std::nullopt, true}, SetBlock{{}, 0, Generation{0}, true}, SpawnItem{{}, {}, {1, 1}, 10000, 0, true},
            PlayerUseAnimal{{7, 19}, {1}, 1}, PlayerFeedAnimal{{7, 19}, {1}, 1}};
}

std::array<CommandBody, 7> malformed() {
    auto inputs = extensions();
    std::get<SpawnAnimal>(inputs[0]).egg_lay_time = 0;
    std::get<PlayerUse>(inputs[1]).spared = true;
    std::get<PlayerBreak>(inputs[2]).spared = true;
    std::get<SpawnItem>(inputs[5]).velocity.x = 2;
    return {inputs[0], inputs[1], inputs[2], SpawnAnimal{AnimalSpecies::chicken, {0, 1, 0}}, inputs[5],
            PlayerUseAnimal{{7, 19}, {1}, 2}, PlayerFeedAnimal{{7, 19}, {1}, 2}};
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
    // The tags are still reserved on both older histories. Every
    // history rejects an invalid payload, even a v14 player world.
    for (const auto& body : malformed())
        require(q.admit(body) == std::unexpected(ErrorCode::invalid_argument) && q.size() == 1 && q.next_admission() == 18,
                "an invalid input consumes no admission");
    require(q.admit(SetBlock{{}, 0, Generation{0}}) == 18 && q.drain().size() == 2, "direct set remains admissible");
    for (const auto& body : extensions()) require(q.admit(body).has_value(), "valid input in a version-neutral queue");
    require(q.drain().size() == extensions().size(), "all command shapes");
    const auto bad = malformed();
    const auto valid = extensions();
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto check = [&](std::string_view rules, std::span<const CommandBody> rejected) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            for (const auto& factory : {circuit::oracle::oracle_engine_factory(), runtime::strict_engine_factory(),
                                        runtime::server_engine_factory()}) {
                const auto state = persistent_rules(rules) ? empty_state() : WorldDump{};
                const auto engine = factory(bundle, 7, {}, &state);
                engine->advance({{1, SetDayTime{10}}});
                const auto before = engine->dump();
                const auto trace = engine->trace();
                const auto events = engine->events();
                for (const auto& body : rejected) {
                    bool refused = false;
                    try { engine->advance({{2, SetDayTime{20}}, {3, body}}); }
                    catch (const std::invalid_argument&) { refused = true; }
                    require(refused && engine->time() == 1 && engine->dump() == before && engine->trace() == trace &&
                            engine->events() == events, "reject the entire batch before time or identity reservations change");
                }
                engine->advance({{2, SetDayTime{20}}});
                require(engine->time() == 2, "preflight refusal does not poison a later supported tick");
            }
        };
        check(player_rules, bad);
        // Until the rule is enabled, even a valid tag 65 must be refused before advancing time.
        check(player_rules, std::span{valid}.last(1));
        check(identity_rules, valid);
        check((*BundleRegistry::select_for_simulation(id))->rules->id, valid);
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

CIRCUIT_TEST("animal feeding is recoverable only after a complete checksummed player record") {
    const Path root("/feeding");
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        MemoryFilesystem fs;
        const auto rules = std::string(player_rules);
        const auto dir = [&](MemoryFilesystem& disk) { return storage::WorldDirectory(disk, root, id, rules, ns); };
        const TickInput one{1, {{1, SetDayTime{2}}, {2, PlayerFeedAnimal{{7, 19}, {1}, 1}}, {3, SetDayTime{5}}}};
        {
            auto writer = dir(fs);
            writer.checkpoint({id, rules, 7, empty_state(), {}}).value();
            writer.checkpoint_columns({id, rules, 7, empty_state(), {}}).value();
            writer.append(one, true).value();
        }
        const auto segment = root / storage::segment_name(0, 2);
        const auto previous = fs.read_file(segment).value();
        require(previous.at(7) == std::byte{18}, "same v14 history family");
        auto disk = fs.crashed();
        auto reader = dir(disk);
        auto recovered = reader.recover().value().value();
        require(recovered.inputs == std::vector{one} && !reader.append({2, {}}, true) &&
                disk.read_file(segment) == previous, "full ordered input and no append before a fresh checkpoint");
        recovered.checkpoint.state.time = 1;
        reader.checkpoint_columns(recovered.checkpoint).value();
        reader.append({2, {}}, true).value();
        auto next = disk.crashed();
        const auto replayed = dir(next).recover().value().value();
        require(replayed.checkpoint.state.time == 1 && replayed.inputs == std::vector{TickInput{2, {}}},
                "new generation starts at the recovered time");
    }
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
            const auto bad = malformed();
            const auto valid = extensions();
            const auto rejected = rules == player_rules ? std::span<const CommandBody>{bad} : std::span<const CommandBody>{valid};
            for (const auto& body : rejected)
                require(!world.append({1, {{1, SetDayTime{50}}, {2, body}}}, true) && !world.last_tick() &&
                        fs.operations() == operations && fs.read_file(segment) == header, "reject before writing any command");
            world.append(active, true).value();
            for (const auto& body : valid) {
                auto crash = fs.crashed();
                auto& file = *crash.bytes(segment);
                const TickInput next{2, {{2, SetDayTime{300}}, {3, body}}};
                frame(file, next);
                const auto complete = file;
                storage::WorldDirectory reader(crash, root, id, std::string(rules), uuid);
                const auto attempt = reader.recover();
                if (rules == player_rules) {
                    require(attempt && *attempt && (**attempt).inputs == std::vector{active, next} && file == complete,
                            "complete player records recover in admission order");
                } else {
                    require(!attempt && attempt.error().contains("undecodable record"),
                            "a complete record cannot be discarded as a torn tail");
                    require(!reader.append({2, {}}, true) && file == complete, "preserve failed recovery for diagnosis");
                }
                file.pop_back();
                const auto recovered = reader.recover().value().value();
                require(recovered.inputs == std::vector{active} && !recovered.notes.empty(), "actual torn suffix preserves prior inputs");
            }
        }
    }
}

CIRCUIT_TEST("sneak release cannot upgrade an old history or partially execute an invalid batch") {
    const TickInput valid{1, {{1, SetDayTime{17}}, {2, PlayerSneak{{7, 19}, false}}}};
    const TickInput invalid{1, {{1, SetDayTime{17}}, {2, PlayerSneak{{}, false}}}};
    const Path root("/release");
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, identity_rules, (*BundleRegistry::select_for_simulation(id))->rules->id}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            const auto uuid = persistent_rules(rules) ? std::optional{ns} : std::nullopt;
            const auto state = uuid ? empty_state() : WorldDump{};
            const auto& rejected = rules == player_rules ? invalid : valid;
            for (const auto& factory : {circuit::oracle::oracle_engine_factory(), runtime::strict_engine_factory(),
                                        runtime::server_engine_factory()}) {
                auto engine = factory(bundle, 7, {}, &state);
                const auto before = engine->dump();
                bool refused = false;
                try { engine->advance(rejected.commands); }
                catch (const std::invalid_argument&) { refused = true; }
                require(refused && engine->dump() == before, "no effect from the preceding command");
            }
            MemoryFilesystem fs;
            storage::WorldDirectory writer(fs, root, id, std::string(rules), uuid);
            writer.checkpoint({id, std::string(rules), 7, state, {}}).value();
            const auto segment = root / storage::segment_name(0, 1);
            const auto header = fs.read_file(segment).value();
            require(!writer.append(rejected, true) && !writer.last_tick() && fs.read_file(segment) == header,
                    "unsupported release cannot append");
            auto crash = fs.crashed();
            auto& bytes = *crash.bytes(segment);
            frame(bytes, valid);
            const auto complete = bytes;
            storage::WorldDirectory reader(crash, root, id, std::string(rules), uuid);
            const auto replay = reader.recover();
            if (rules == player_rules)
                require(replay && *replay && (**replay).inputs == std::vector{valid}, "recover the release under v14");
            else
                require(!replay && replay.error().contains("undecodable record"), "legacy readers must refuse the release");
            require(bytes == complete, "a complete WAL record must remain intact");
        }
    }
}
} // namespace

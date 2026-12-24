// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/storage/columns.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace gameplay = circuit::gameplay;
namespace runtime = circuit::runtime;
using namespace storage::detail;
using storage::Checkpoint;
using storage::WorldDirectory;
using Bytes = std::vector<std::byte>;

constexpr circuit::entity::Uuid monster_world{810, 188};
constexpr auto ow = DimensionId::overworld;
Checkpoint habitat(const char* id) {
    Checkpoint c{id, std::string(portal_rules), 33, {}, {}};
    c.state.entity_namespace = monster_world;
    c.state.next_entity_id = 1;
    return c;
}

Bytes reseal(Bytes bytes) {
    bytes.resize(bytes.size() - 32);
    const auto hex = storage::sha256_hex(bytes);
    for (std::size_t i = 0; i < hex.size(); i += 2) bytes.push_back(std::byte(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return bytes;
}

CIRCUIT_TEST("monster spawning is a world decision that survives a cold empty world and every column generation") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = habitat(id);
        const auto original = c;
        const auto legacy = saving_format(c).value();
        const auto previous = storage::encode_checkpoint(c);
        require(previous.at(11) == std::byte{55} && !storage::decode_checkpoint(previous)->state.spawn_monsters,
                "existing worlds keep the default");
        c.state.spawn_monsters = true;
        const auto encoded = storage::encode_checkpoint(c);
        const auto selected = saving_format(c).value();
        require(encoded.at(11) == std::byte{133} && encoded.at(15) == std::byte{55} &&
                selected.spawn_monsters && storage::decode_checkpoint(encoded) == c &&
                storage::checkpoint_body(c) == storage::checkpoint_body(original), "one world marker carries the decision");
        require(original.state != c.state && digest(original.state) != digest(c.state) &&
                gameplay::first_difference(original.state, c.state) == "monster spawning" &&
                runtime::changes_between(original.state, c.state).world &&
                runtime::persistence_between(original.state, c.state).world, "history and both change feeds distinguish it");
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        for (const auto& make : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()})
            require(make(bundle, c.seed, {}, &c.state)->dump() == c.state, "empty restoration keeps the switch");
        bool refused{};
        try { (void)encode_header(c, legacy); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "old envelope cannot erase a live switch");
        c.state.spawn_monsters = false;
        require(storage::encode_checkpoint(c) == previous, "no marker and identical original bytes");
        refused = false;
        try { (void)encode_header(c, selected); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a mismatched envelope cannot turn spawning on");
        c.state.spawn_monsters = true;
        for (bool columns : {false, true}) {
            auto world = c;
            MemoryFilesystem disk;
            const Path path = "/habitat";
            for (bool empty : {true, false}) {
                WorldDirectory writer(disk, path, id, world.rules_id, monster_world);
                const auto prior = writer.recover().value();
                if (empty) require(!prior, "start empty");
                else {
                    require(prior && prior->checkpoint == c, "world flag before the first column");
                    world.state.level(ow).chunks.push_back({{}, 1, ChunkLevel::unloaded});
                }
                if (columns) writer.checkpoint_columns(world).value();
                else writer.checkpoint(world).value();
            }
            const auto got = WorldDirectory(disk, path, id, world.rules_id, monster_world).recover().value().value();
            require(got.notes.empty() && got.checkpoint == world, "cold header and columns agree");
        }
    }
}

CIRCUIT_TEST("monster spawning rejects duplicated, misplaced and pre-v15 world markers") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto c = habitat(id);
        c.state.spawn_monsters = true;
        c.state.default_game_mode = 0;
        const auto both = storage::encode_checkpoint(c);
        require(both.at(11) == std::byte{133} && both.at(15) == std::byte{89} && storage::decode_checkpoint(both) == c,
                "outer world marker and existing mode");
        const auto reject = [](Bytes altered) {
            bool unsupported{};
            require(!decode_header(reseal(std::move(altered)), {}, true, &unsupported) && unsupported, "no silent fallback");
        };
        auto duplicate = both;
        duplicate.insert(duplicate.begin() + 8, both.begin() + 8, both.begin() + 12);
        reject(duplicate);
        auto swapped = both;
        std::swap(swapped.at(11), swapped.at(15));
        reject(swapped);
        c.state.default_game_mode.reset();
        c.state.spawn_monsters = false;
        c.rules_id = player_rules;
        auto old = storage::encode_checkpoint(c);
        require(storage::decode_checkpoint(old) == c, "old player rules still accepted");
        old.insert(old.begin() + 8, both.begin() + 8, both.begin() + 12);
        reject(old);
        c.state.spawn_monsters = true;
        require(!saving_format(c), "base 55 alone is insufficient");
        const auto& old_bundle = **BundleRegistry::select_for_replay(id, player_rules);
        for (const auto& make : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            bool refused{};
            try { (void)make(old_bundle, c.seed, {}, &c.state); } catch (const std::invalid_argument&) { refused = true; }
            require(refused, "inactive rules cannot silently adopt the decision");
        }
        auto& level = c.state.level(ow);
        level.chunks.push_back({{}, 1, ChunkLevel::unloaded});
        auto column = encode_column(level, 55);
        column.insert(column.begin() + 8, both.begin() + 8, both.begin() + 12);
        require(!decode_column(column, {ow, {}}, 55), "the switch belongs to the whole world");
    }
}

CIRCUIT_TEST("fish spawning keeps marker 143 independent of monsters and the world body") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool monsters : {false, true}) {
        auto c = habitat(id);
        c.state.spawn_monsters = monsters;
        const auto previous = c;
        const auto old = storage::encode_checkpoint(c);
        const auto layout = saving_format(c).value();
        c.state.spawn_water_ambient = true;
        const auto bytes = storage::encode_checkpoint(c);
        const auto selected = saving_format(c).value();
        require(bytes.at(11) == std::byte{143} && bytes.at(15) == old.at(11) && selected.spawn_water_ambient &&
                storage::decode_checkpoint(bytes) == c && storage::checkpoint_body(c) == storage::checkpoint_body(previous),
                "the envelope alone stores the decision");
        require(runtime::changes_between(previous.state, c.state).world && runtime::persistence_between(previous.state, c.state).world &&
                digest(previous.state) != digest(c.state) && gameplay::first_difference(previous.state, c.state) == "water ambient spawning",
                "readers observe a changed history");
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        for (const auto& make : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()})
            require(make(bundle, c.seed, {}, &c.state)->dump() == c.state, "the switch survives an empty restore");
        for (bool columns : {false, true}) {
            MemoryFilesystem disk;
            const Path path = "/water";
            auto saved = c;
            saved.state.level(ow).chunks.push_back({{}, 1, ChunkLevel::unloaded});
            WorldDirectory writer(disk, path, id, c.rules_id, monster_world);
            writer.recover().value();
            if (columns) writer.checkpoint_columns(saved).value();
            else writer.checkpoint(saved).value();
            auto crashed = disk.crashed();
            const auto copy = WorldDirectory(crashed, path, id, c.rules_id, monster_world).recover().value().value();
            require(copy.notes.empty() && copy.checkpoint == saved, "the world header survives a crash");
            auto column = encode_column(saved.state.overworld(), 55);
            column.insert(column.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
            require(!decode_column(column, {ow, {}}, 55), "individual columns cannot set the population mode");
        }
        bool refused{};
        try { (void)encode_header(c, layout); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "the previous layout cannot erase spawning");
        c.state.spawn_water_ambient = false;
        require(storage::encode_checkpoint(c) == old, "the disabled setting preserves earlier bytes");
        refused = false;
        try { (void)encode_header(c, selected); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "an envelope cannot silently enable spawning");

        auto duplicate = bytes;
        duplicate.insert(duplicate.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
        require(!storage::decode_checkpoint(reseal(duplicate)), "duplicate marker");
        c.rules_id = player_rules;
        c.state.spawn_monsters = false;
        auto legacy = storage::encode_checkpoint(c);
        legacy.insert(legacy.begin() + 8, bytes.begin() + 8, bytes.begin() + 12);
        require(!storage::decode_checkpoint(reseal(legacy)), "earlier rules reject the switch");
        c.state.spawn_water_ambient = true;
        require(!saving_format(c), "earlier rules cannot save it");
    }
}

} // namespace

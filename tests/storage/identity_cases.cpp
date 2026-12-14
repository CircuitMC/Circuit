// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <array>

namespace {
using namespace circuit::test;
using namespace circuit::entity;
namespace storage = circuit::storage;
constexpr Uuid world_namespace{11, 29};
constexpr std::uint64_t prefix = 0x0043697263756974ULL;

CIRCUIT_TEST("entity identity: require the committed tail even after a clean format 53 recovery") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        circuit::oracle::Oracle oracle(bundle, 7);
        Admissions admit;
        const auto levels = [](auto i) { return i == 1 ? DimensionId::overworld : DimensionId::the_nether; };
        oracle.advance(admit({ticket(1, {}, 0), ticket(2, {}, 0), ticket(3, {5, 0}, 0)}, levels));
        const SpawnItem item{{4.5, 12, 4.5}, {}, {items::stone, 3}};
        oracle.advance(admit({item, item, SpawnItem{{84.5, 12, 4.5}, {}, {items::stone, 1}}}, levels));
        oracle.advance(admit({RemoveTicket{1}, RemoveTicket{2}}, levels));
        const storage::Checkpoint base{version, std::string(bundle.rules->id), 7, oracle.dump(), {}};
        MemoryFilesystem fs;
        const Path root = "/world";
        const auto segment = root / storage::segment_name(3, 1);
        std::size_t header;
        {
            storage::WorldDirectory dir(fs, root, version, base.rules_id);
            dir.checkpoint(base).value();
            header = fs.bytes(segment)->size();
            dir.append({4, admit({ticket(4, {}, 0)})}, true).value();
        }
        const auto& bytes = *fs.bytes(root / storage::checkpoint_name(3, 1));
        require(bytes.at(8) == std::byte{} && bytes.at(9) == std::byte{} && bytes.at(10) == std::byte{} &&
                bytes.at(11) == std::byte{53}, "format 53 fixture");
        const LegacySource source{53, version, base.rules_id, storage::sha256_hex(*fs.bytes(root / "manifest")),
                                  storage::sha256_hex(bytes)};
        const CommittedTail tail{source.manifest_sha256, 4};
        const auto replay = [&] {
            storage::WorldDirectory dir(fs, root, version, base.rules_id);
            const auto recovery = dir.recover().value().value();
            require(recovery.notes.empty(), "neither history reports a torn record");
            circuit::oracle::Oracle restored(bundle, 7, recovery.checkpoint.state);
            for (const auto& input : recovery.inputs) restored.advance(input.commands);
            return restored.dump();
        };
        auto world = replay();
        const auto* waiting = entity_in(world, {2});
        require(world.time == 4 && waiting && waiting->returns == 5, "overworld item awaits return");
        const auto& nether = world.level(DimensionId::the_nether);
        const auto saved = std::ranges::find(nether.chunks, ChunkPos{}, &WorldDump::Chunk::pos);
        const auto live = std::ranges::find(nether.chunks, ChunkPos{5, 0}, &WorldDump::Chunk::pos);
        require(nether.entities.size() == 2 && saved != nether.chunks.end() && saved->level == ChunkLevel::unloaded &&
                live != nether.chunks.end() && live->level == ChunkLevel::entity_ticking,
                "one saved item and one active item");
        const auto plan = plan_format_53(world, source, tail, world_namespace).value();
        const std::vector<Identity> expected{{{1}, {prefix, 1}}, {{2}, {prefix, 2}}, {{3}, {prefix, 3}}};
        require(plan == IdentityPlan{source, 4, world_namespace, expected}, "all levels in logical order");
        const std::array reserved{PlayerKey{prefix, 1}};
        require(!plan_format_53(world, source, tail, world_namespace, reserved), "saved entity conflicts with player");
        std::ranges::reverse(world.levels);
        for (auto& level : world.levels) std::ranges::reverse(level.entities);
        require(plan_format_53(world, source, tail, world_namespace) == plan, "storage order independent");

        fs.bytes(segment)->resize(header);
        const auto short_world = replay();
        require(short_world.time == 3 && !plan_format_53(short_world, source, tail, world_namespace),
                "a missing whole record must block the plan");
    }
}

CIRCUIT_TEST("entity identity: reject absent, mismatched or unsupported migration evidence") {
    WorldDump world;
    world.next_entity_id = 1;
    const LegacySource source{53, "java-1.21.4", "circuit-reference-rules-v12", std::string(64, 'a'), std::string(64, 'b')};
    const CommittedTail tail{source.manifest_sha256, 0};
    const auto plan = [&](const auto& from) { return plan_format_53(world, from, tail, world_namespace); };
    require(plan(source).value().identities.empty(), "tick zero with a commitment is valid");
    require(!plan_format_53(world, source, std::nullopt, world_namespace), "missing independent commitment");
    require(!plan_format_53(world, source, tail, {}), "unspecified namespace");
    auto changed = source;
    changed.manifest_sha256 = source.checkpoint_sha256;
    require(!plan(changed), "another manifest at the same tick");
    changed = source;
    changed.checkpoint_sha256.clear();
    require(!plan(changed), "missing base digest");
    changed = source;
    changed.checkpoint_sha256.back() = 'g';
    require(!plan(changed), "invalid base digest");
    changed = source;
    changed.format = 52;
    require(!plan(changed), "another format");
    changed = source;
    changed.rules_id += "-unknown";
    require(!plan(changed), "unavailable rules");
    changed = source;
    changed.bundle_id = "unknown";
    require(!plan(changed), "unavailable bundle");
    world.time = 1;
    require(!plan(source), "replayed past the committed tick");
}

CIRCUIT_TEST("entity identity: check full width ids, mapping coverage and global occupancy") {
    WorldDump world;
    constexpr std::uint64_t high = (1ULL << 32) + 1;
    world.next_entity_id = high + 1;
    world.level(DimensionId::overworld).entities.emplace_back().id = {1};
    world.level(DimensionId::the_nether).entities.emplace_back().id = {high};
    const std::array identities{Identity{{1}, {prefix, 1}}, Identity{{high}, {prefix, high}}};
    const auto valid = [&](const auto& entries) { return validate_identities(world, entries).has_value(); };
    require(valid(identities), "full logical ids");
    const Identity imported{{high}, {42, 5}};
    require(valid(std::array{identities.front(), imported}), "a distinct external UUID");
    require(!valid(std::array{imported}), "missing entity");
    require(!valid(std::array{identities.front(), imported, imported}), "repeated assignment");
    require(!valid(std::array{identities.front(), imported, Identity{{2}, {8, 9}}}), "orphan assignment");
    require(!valid(std::array{identities.front(), Identity{{high}, {}}}), "nil UUID");
    require(!valid(std::array{identities.front(), Identity{{high}, {prefix, 1}}}), "duplicate UUID");
    const PlayerKey player{prefix, high};
    require(!validate_identities(world, identities, std::array{player}), "reserved player");
    world.players.emplace_back().player = player;
    require(!valid(identities), "inventory");
    world.players.clear();
    world.maps.emplace_back().holders.push_back({player});
    require(!valid(identities), "map holder");
    world.maps.clear();
    auto& level = world.levels.front();
    level.block_entities.emplace_back().second.viewers.push_back(player);
    require(!valid(identities), "container viewer");
    level.block_entities.clear();
    level.presences.emplace_back().player = player;
    require(!valid(identities), "presence in another level");
    level.presences.clear();
    level.entities.front().id = {high};
    require(!valid(identities), "duplicate logical id across levels");
    level.entities.front().id = {0};
    require(!valid(std::array{Identity{{0}, {prefix, 1}}, imported}), "zero logical id");
    level.entities.front().id = {1};
    world.next_entity_id = high;
    require(!valid(identities), "logical id not allocated");
    world.next_entity_id = 0;
    require(!valid(identities), "wrapped allocator");
}
} // namespace

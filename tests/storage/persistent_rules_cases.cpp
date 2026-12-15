// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::entity;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;
constexpr Uuid ns{11, 29};
constexpr auto rules = circuit::contracts::identity_rules;
constexpr auto overworld = DimensionId::overworld;

CIRCUIT_TEST("persistent rules replay after format 53 migration, including a birth during a logical rekey") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& legacy = **BundleRegistry::select_for_simulation(id);
        const auto& current = **BundleRegistry::select_for_replay(id, rules);
        require(current.rules->id == rules && legacy.rules->id != rules &&
                *BundleRegistry::select_for_replay(id, legacy.rules->id) == &legacy, "explicit selection");
        require(!BundleRegistry::select_for_replay(id, "unknown") &&
                !BundleRegistry::select_for_replay("java-1.20.4", rules), "no silent fallback");
        Admissions admit;
        const SpawnItem item{{4.5, 28, 4.5}, {}, {items::stone, 1}};
        auto engine = runtime::strict_engine_factory()(legacy, 7, {}, nullptr);
        engine->advance(admit({ticket(1, {}, 0)}));
        engine->advance(admit({item}));
        engine->advance(admit({RemoveTicket{1}}));
        engine->advance(admit({ticket(2, {}, 0)}));
        const storage::Checkpoint old{id, std::string(legacy.rules->id), 7, engine->dump(), {}};
        const auto bytes = storage::encode_checkpoint(old);
        const LegacySource source{53, id, old.rules_id, std::string(64, 'a'), storage::sha256_hex(bytes)};
        const CommittedTail tail{source.manifest_sha256, old.state.time};
        auto target = storage::upgrade_format_53(bytes, source.checkpoint_sha256, source, tail, ns).value();
        target.rules_id = rules;
        const auto original = entity_in(target.state, {1})->uuid;
        require(original != Uuid{} && entity_in(target.state, {1})->returns == 5, "return pending at migration");
        const auto strict = runtime::strict_engine_factory(), oracle = circuit::oracle::oracle_engine_factory();
        for (const auto& factory : {strict, oracle}) {
            for (const auto* missing : {static_cast<const WorldDump*>(nullptr), &old.state}) {
                bool failed = false;
                try {
                    factory(current, 7, {}, missing);
                } catch (const std::invalid_argument&) { failed = true; }
                require(failed, "identity cannot be silently invented");
            }
        }
        auto reference = oracle(current, 7, {}, &target.state);
        const auto step = [&](std::vector<CommandBody> commands) {
            const auto file = storage::encode_checkpoint(target);
            const auto saved = storage::decode_checkpoint(file, {.expected_entity_namespace = ns}).value();
            const auto& bundle = **BundleRegistry::select_for_replay(saved.bundle_id, saved.rules_id);
            engine = strict(bundle, saved.seed, {}, &saved.state);
            auto server = runtime::server_engine_factory()(bundle, saved.seed, {}, &saved.state);
            const auto inputs = admit(std::move(commands));
            reference->advance(inputs);
            engine->advance(inputs);
            server->advance(inputs);
            target.state = reference->dump();
            require(engine->dump() == target.state && engine->trace() == reference->trace() &&
                    engine->changes() == reference->changes() && engine->persistence() == reference->persistence(), "v13 replay");
            require(server->dump() == target.state && server->events() == reference->events() && server->trace().empty(), "server replay");
        };
        const auto first = birth_identity(ns, {2}, [](Uuid) { return false; }).value().uuid;
        const auto second = birth_identity(ns, {2}, [&](Uuid uuid) { return uuid == first; }).value().uuid;
        const PlayerKey player{first.high, first.low};
        step({PlayerPresence{player, {0., 1., 0.}}, SpawnItem{{9.5, 30, 4.5}, {}, {items::stone, 1}}});
        require(target.state.next_entity_id == 4 && engine->entity(overworld, {2})->uuid == second &&
                engine->entity(overworld, {3})->uuid == original, "player reservation and logical rekey");
        const PlayerKey conflict{second.high, second.low};
        step({SetPlayerSlot{conflict, 36, {items::stone, 1}}, PlayerPresence{conflict, {0., 1., 0.}}});
        require(!engine->player(conflict) && of_kind(engine->events(), TraceKind::command_rejected).size() == 2, "reject collision");
        step({RemoveEntity{{2}}, SetPlayerSlot{conflict, 36, {items::stone, 1}}});
        require(engine->player(conflict).has_value() && !engine->entity(overworld, {2}), "only permanent removal frees a UUID");
        step({RemoveTicket{2}});
        step({ticket(3, {}, 0)});
        step({});
        require(engine->entity(overworld, {4})->uuid == original && target.state.entity_namespace == ns,
                "a second unload and restore keep the same UUID");
    }
}
} // namespace

namespace {
CIRCUIT_TEST("publishing persistent rules has one crash boundary and never reopens a retired history") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        using Directory = storage::WorldDirectory;
        const auto& legacy = **BundleRegistry::select_for_simulation(id);
        const auto& current = **BundleRegistry::select_for_replay(id, rules);
        const auto original = std::string(legacy.rules->id), upgraded = std::string(rules);
        const Path root = "/copy";
        MemoryFilesystem initial;
        auto engine = runtime::strict_engine_factory()(legacy, 7, {}, nullptr);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0)}));
        storage::Checkpoint old{id, original, 7, engine->dump(), {}};
        {
            Directory dir(initial, root, id, original);
            dir.checkpoint(old).value();
            const auto input = admit({SpawnItem{{4.5, 28, 4.5}, {}, {items::stone, 1}}});
            dir.append({2, input}, true).value();
            engine->advance(input);
        }
        const LegacySource source{53, id, original, storage::sha256_hex(*initial.bytes(root / "manifest")),
                                  storage::sha256_hex(storage::encode_checkpoint(old))};
        old.state = engine->dump();
        const auto replayed = storage::encode_checkpoint(old);
        Directory::Upgrade proof{source, {source.manifest_sha256, 2}, ns, storage::sha256_hex(replayed), {}};
        auto target = storage::upgrade_format_53(replayed, proof.replayed_sha256, source, proof.tail, ns).value();
        target.rules_id = upgraded;
        proof.target_sha256 = storage::sha256_hex(storage::encode_checkpoint(target));
        auto attempt = [&](MemoryFilesystem& fs, std::size_t fail, bool transient = false) {
            Directory dir(fs, root, id, original);
            const auto recovered = dir.recover().value().value();
            require(recovered.inputs.size() == 1 && dir.last_tick() == 2, "replayed tail");
            require(!Directory(fs, root, id, upgraded, ns).acquire(), "one owner");
            auto mismatch = proof;
            mismatch.target_sha256[0] ^= 1;
            require(!dir.publish_identity(mismatch, replayed), "external target receipt");
            mismatch = proof;
            mismatch.tail.tick--;
            require(!dir.publish_identity(mismatch, replayed), "external tail tick");
            const auto start = fs.operations();
            if (transient) fs.fail_once(start + fail, "transient failure");
            else if (fail != SIZE_MAX) fs.crash_at(start + fail);
            const auto ok = dir.publish_identity(proof, replayed);
            require(ok.has_value() == (fail == SIZE_MAX), "failure reported");
            if (ok) require(!dir.checkpoint(old) && !dir.append({3, {}}, true), "retired writer");
            return fs.operations() - start;
        };
        const auto verify = [&](MemoryFilesystem fs) {
            require(!Directory(fs, root, id, original).recover() && !Directory(fs, root, id, original).checkpoint(old),
                    "no legacy recovery or checkpoint overwrite");
            require(!Directory(fs, root, id, upgraded).recover() && !Directory(fs, root, id, upgraded, Uuid{4, 7}).recover(),
                    "require external namespace");
            {
                Directory directory(fs, root, id, upgraded, ns);
                const auto recovery = directory.recover().value().value();
                require(recovery.checkpoint == target && recovery.inputs.empty(), "published generation");
                directory.checkpoint(target).value();
                directory.append({3, {}}, true).value();
            }
            Directory directory(fs, root, id, upgraded, ns);
            const auto recovery = directory.recover().value().value();
            auto resumed = runtime::server_engine_factory()(current, 7, {}, &recovery.checkpoint.state);
            for (const auto& input : recovery.inputs) resumed->advance(input.commands);
            require(resumed->time() == 3 && resumed->entity(overworld, {1})->uuid == entity_in(target.state, {1})->uuid,
                    "reopened target accepts a new log");
        };
        auto success = initial.crashed();
        const auto operations = attempt(success, SIZE_MAX);
        require(operations == 8, "two staged files and one durable manifest");
        verify(success.crashed());
        for (std::size_t i = 0; i < operations; ++i) {
            auto image = initial.crashed();
            attempt(image, i);
            auto retry = image.crashed();
            require(Directory::identity(retry, root).value()->rules_id == original, "old generation until directory sync");
            attempt(retry, SIZE_MAX);
            verify(retry.crashed());
            auto live = initial.crashed();
            attempt(live, i, true);
            if (Directory::identity(live, root).value()->rules_id == original) attempt(live, SIZE_MAX);
            else live.sync_directory(root).value();
            verify(live.crashed());
        }
    }
}
} // namespace

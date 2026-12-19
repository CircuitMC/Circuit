// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/engine_run.hpp"
#include "../support/scenario.hpp"
#include "memory_fs.hpp"
#include <circuit/entity/identity.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <algorithm>
#include <limits>
#include <span>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;
using circuit::entity::Uuid;
constexpr Uuid ns{67, 89};
constexpr PlayerKey key{85, 96};
constexpr auto ow = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr Vec3 spawn{2.5, 1, 1.5};

WorldDump initial() {
    WorldDump empty;
    empty.entity_namespace = ns;
    empty.next_entity_id = 1;
    return empty;
}

CIRCUIT_TEST("avatar history drives a lamp, leaves and teleports, then restores drops and effects on both versions") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const auto rules = std::string(player_rules);
        runtime::EngineOptions options;
        options.overworld_floor_y = 0;
        storage::Checkpoint target{id, rules, 7, initial(), {}};
        EngineRun run;
        const auto strict = run.factory();
        auto reference = circuit::oracle::oracle_engine_factory()(bundle, 7, options, &target.state);
        auto server = runtime::server_engine_factory()(bundle, 7, options, &target.state);
        MemoryFilesystem fs;
        ReplayLog log{id, rules, 7, {}, std::string(bundle.rules->block_registry)};
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> batch, DimensionId dim = ow) {
            const auto checkpoint = storage::encode_checkpoint(target);
            require(checkpoint.at(11) == std::byte{55}, "player format");
            const auto loaded = storage::decode_checkpoint(checkpoint, {.expected_entity_namespace = ns}).value();
            require(loaded == target && digest(loaded.state) == digest(target.state), "checkpoint at each step");
            auto actual = strict(bundle, 7, options, &loaded.state);
            auto& input = log.ticks.emplace_back(target.state.time + 1, admit(std::move(batch), [=](auto) { return dim; }));
            reference->advance(input.commands);
            server->advance(input.commands);
            actual->advance(input.commands);
            target.state = reference->dump();
            require(actual->dump() == target.state && digest(actual->dump()) == digest(target.state), "restored strict");
            require(actual->trace() == reference->trace() && actual->events() == reference->events() &&
                    actual->changes() == reference->changes() && actual->persistence() == reference->persistence(), "player observation");
            require(server->trace().empty() && server->events() == actual->events() && server->dump() == target.state, "server tick");
        };
        step({ticket(1, {}, 0), PlayerPresence{key, spawn, false, true, 2}, SetPlayerSlot{key, 38, {items::stone, 3}}});
        const auto avatar = [&] { return server->player(key).value().avatar.value(); };
        require(avatar().living.ticks_alive == 1 && avatar().game_mode == 1 && avatar().held == 2, "joined creative");
        constexpr BlockPos lever{2, 1, 2}, lamp{3, 1, 2};
        PlayerUse click{key, 38, lever, Direction::up, Direction::north, Direction::north, false, false, 3, 3};
        step({place(lever, blocks::lever()), place(lamp, blocks::lamp()), click});
        require(server->block(ow, lamp) == blocks::lamp(true) && server->player(key)->slots[38].count == 3, "lit by held hand");
        const auto speed = effects::id("speed").value();
        step({PlayerMode{key, 0}, click, PlayerEffect{key, speed, 0, 80}, PlayerEffect{key, speed, 2, 5},
              PlayerMove{key, {3.5, 1, 1.5}, 90, -20, true, true}});
        require(of_kind(server->events(), TraceKind::command_rejected).size() == 1, "refused stale creative use");
        require(avatar().position.x == 3.5 && avatar().yaw == 90 && avatar().exhaustion > 0 &&
                avatar().living.effects.at(0).levels.size() == 2, "move and hidden effect");
        const auto saved = target;
        const auto inf = std::numeric_limits<double>::infinity();
        step({PlayerMove{key, {inf, 0, 0}}, PlayerPresence{key, {0, inf, 0}}, PlayerPresence{key, spawn, false, true, 9},
              PlayerMove{key, {1000, 60, 1}}, PlayerMove{key, spawn, std::numeric_limits<float>::infinity()},
              PlayerMode{key, 99}, PlayerHurt{key, 3, 255}, PlayerEffect{key, speed, 256, 3}, PlayerPresence{key, {}, false, false}});
        const auto offline = avatar();
        require(of_kind(server->events(), TraceKind::command_rejected).size() == 8 && offline == *saved.state.players[0].avatar,
                "invalid commands leave player unchanged");
        step({PlayerMove{key, spawn}, PlayerHurt{key, 1}, PlayerMode{key, 1}});
        require(avatar() == offline && of_kind(server->events(), TraceKind::command_rejected).size() == 3, "no offline tick or input");
        step({ticket(2, {}, 0), PlayerPresence{key, {2.5, 8, 1.5}, false, true, 2}}, nether);
        require(avatar().dimension == nether && avatar().living.ticks_alive == offline.living.ticks_alive + 1 &&
                avatar().game_mode == 0, "one tick in destination");
        step({PlayerHurt{key, 3, static_cast<std::uint8_t>(Harm::magic)}});
        require(avatar().living.health == 20 && of_kind(server->events(), TraceKind::command_rejected).size() == 1, "wrong dimension");
        step({PlayerPresence{key, spawn, false, true, 2}, PlayerHurt{key, 3, static_cast<std::uint8_t>(Harm::magic)}});
        require(avatar().living.health == 17, "hurt after teleport");
        step({PlayerHurt{key, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        require(avatar().living.dead && server->player(key)->slots[38].empty() && server->entity(ow, {1}).value().item().stack.count == 3,
                "single death drop");
        const auto dead = avatar();
        step({PlayerPresence{key, spawn}, PlayerResume{key, 0}, PlayerHurt{key, 3}});
        require(dead == avatar() && target.state.next_entity_id == 2 &&
                of_kind(server->events(), TraceKind::command_rejected).size() == 3, "no repeated death");
        {
            storage::WorldDirectory dir(fs, "/players", id, rules, ns);
            dir.checkpoint(saved).value();
            for (const auto& input : log.ticks)
                if (input.tick > saved.state.time) dir.append(input, true).value();
        }
        const auto recovered = storage::WorldDirectory(fs, "/players", id, rules, ns).recover().value().value();
        auto resumed = strict(bundle, 7, options, &recovered.checkpoint.state);
        for (const auto& input : recovered.inputs) resumed->advance(input.commands);
        require(resumed->dump() == target.state && digest(resumed->dump()) == digest(target.state), "WAL replay");
        require(!storage::WorldDirectory(fs, "/players", id, std::string(identity_rules), ns).recover(), "no downgrade");
        auto bytes = encode_replay(log).value();
        require(bytes.at(4) == std::byte{25} && decode_replay(bytes).value() == log, "new replay tags");
        bytes[4] = std::byte{24};
        require(!decode_replay(bytes), "old replay format");
        log.rules_id = identity_rules;
        require(!encode_replay(log), "no player commands in v13");
        run.finish_recovery("player_history_v14");
    }
}

CIRCUIT_TEST("avatar history rejects mismatched players and accounts for signed zero, consumption and hunger") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        auto state = initial();
        EngineRun run;
        const auto strict = run.factory();
        auto engine = strict(bundle, 9, {}, &state);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0), PlayerPresence{key, spawn}, PlayerMode{key, 0},
                               SetPlayerSlot{key, 36, {items::bread, 2}}}));
        state = engine->dump();
        auto& a = state.players.at(0).avatar.value();
        const auto hash = digest(state);
        a.yaw = -0.f;
        require(hash != digest(state), "avatar float bits");
        a.food = 14;
        a.saturation = 0;
        storage::Checkpoint c{id, std::string(player_rules), 9, state, {}};
        const auto bytes = storage::encode_checkpoint(c);
        const auto loaded = storage::decode_checkpoint(bytes).value();
        require(digest(loaded.state) == digest(state), "signed zero saved");
        engine = strict(bundle, 9, {}, &loaded.state);
        auto reference = circuit::oracle::oracle_engine_factory()(bundle, 9, {}, &loaded.state);
        const auto eat = admit({ConsumeItem{key, 36, {items::bread, 1}, false, spawn}});
        engine->advance(eat);
        reference->advance(eat);
        require(reference->dump() == engine->dump() && reference->trace() == engine->trace() &&
                reference->changes() == engine->changes() && reference->persistence() == engine->persistence() &&
                reference->events() == engine->events(), "consume tick");
        const auto p = engine->player(key).value();
        require(p.slots[36].count == 1 && p.avatar->food == 19 && p.avatar->saturation == 6, "one consumption");
        run.finish_recovery("player_food_v14");
        a.held = 1;
        for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            bool failed = false;
            try { factory(bundle, 9, {}, &state); } catch (const std::invalid_argument&) { failed = true; }
            require(failed, "stale presence");
        }
        c.rules_id = identity_rules;
        bool failed = false;
        try { (void)storage::encode_checkpoint(c); } catch (const std::invalid_argument&) { failed = true; }
        require(failed, "no legacy checkpoint with avatars");
    }
}

CIRCUIT_TEST("avatar selection and rejoin use the latest accepted movement in the same batch") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const auto rules = std::string(player_rules);
        for (const bool accepted : {false, true}) {
            auto state = initial();
            auto actual = runtime::strict_engine_factory()(bundle, 7, {}, &state);
            auto reference = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
            Admissions admit;
            const auto first = admit({ticket(1, {}, 0), PlayerPresence{key, spawn}, PlayerMode{key, 0}});
            actual->advance(first);
            reference->advance(first);
            const storage::Checkpoint base{id, rules, 7, actual->dump(), {}};
            const Vec3 destination{accepted ? 8.5 : 22.5, 1., 1.5};
            const auto expected = accepted ? destination : spawn;
            const PlayerPresence leave{key, {}, false, false};
            const TickInput input{2, admit({PlayerMove{key, destination, 90, 15, true}, PlayerResume{key, 2},
                                            leave, PlayerResume{key, 2}, PlayerResume{key, 12}, PlayerResume{{4, 99}, 0}})};
            MemoryFilesystem fs;
            {
                storage::WorldDirectory dir(fs, "/players", id, rules, ns);
                dir.checkpoint(base).value();
                dir.append(input, true).value();
            }
            const auto history = storage::WorldDirectory(fs, "/players", id, rules, ns).recover().value().value();
            require(history.inputs == std::vector{input}, "resume survives WAL");
            ReplayLog log{id, rules, 7, {input}, std::string(bundle.rules->block_registry)};
            require(decode_replay(encode_replay(log).value()).value() == log, "player resume replay");
            log.rules_id = identity_rules;
            log.ticks = {{2, admit({PlayerResume{key, 0}})}};
            require(!encode_replay(log), "resume requires player rules");
            actual = runtime::strict_engine_factory()(bundle, 7, {}, &history.checkpoint.state);
            actual->advance(history.inputs.front().commands);
            reference->advance(input.commands);
            require(actual->dump() == reference->dump() && actual->trace() == reference->trace() &&
                    actual->changes() == reference->changes() && actual->persistence() == reference->persistence() &&
                    actual->events() == reference->events(), "restored resume");
            auto avatar = actual->player(key).value().avatar.value();
            require(avatar.position == expected && avatar.yaw == (accepted ? 90 : 0) && avatar.pitch == (accepted ? 15 : 0) &&
                    avatar.held == 2 && avatar.game_mode == 0 && avatar.living.ticks_alive == 2, "resume authoritative state");
            require(!actual->player({4, 99}) && of_kind(actual->events(), TraceKind::command_rejected).size() ==
                    (accepted ? 2u : 3u), "no creation or invalid slot");
            actual->advance(admit({PlayerResume{key, 4}, leave}));
            avatar.held = 4;
            require(actual->player(key)->avatar == avatar, "selection persists across leave even without a rejoin");
            actual->advance(admit({PlayerResume{key, 1}}, [](auto) { return nether; }));
            require(actual->player(key)->avatar == avatar && of_kind(actual->events(), TraceKind::command_rejected).size() == 1,
                    "resume cannot teleport to a different dimension");
        }
    }
}

CIRCUIT_TEST("avatar resume uses tag 53 in replay 25 and WAL 18 only") {
    constexpr PlayerKey who{0x8786858483828180ULL, 0x1716151413121110ULL};
    const TickInput input{1, {{0x2726252423222120ULL, PlayerResume{who, 8}, nether}}};
    // A round trip alone cannot detect a tag or field order change in both codecs.
    constexpr std::uint8_t record[]{
        1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, // Tick and command count.
        0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 53, 1, // Admission, tag, dimension.
        0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 8};
    const auto expected = std::as_bytes(std::span{record});
    require(std::ranges::equal(encode_tick_input(input), expected) && decode_tick_input(expected).value() == input,
            "tag 53 and exact player key and slot");
    require(!decode_tick_input(expected, {}, true, true, true, false), "legacy tick decoder refuses resume");
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const std::string rules(player_rules);
        const ReplayLog log{id, rules, 7, {input}, std::string(bundle.rules->block_registry)};
        const auto bytes = encode_replay(log).value();
        require(bytes.size() >= expected.size() && bytes.at(4) == std::byte{25} &&
                std::ranges::equal(std::span(bytes).last(expected.size()), expected) && decode_replay(bytes).value() == log,
                "replay 25 player payload");

        MemoryFilesystem fs;
        {
            storage::WorldDirectory dir(fs, "/wal", id, rules, ns);
            dir.checkpoint({id, rules, 7, initial(), {}}).value();
            dir.append(input, true).value();
        }
        auto durable = fs.crashed();
        const auto files = durable.list("/wal").value();
        const auto segment = std::ranges::find_if(files, [](const auto& name) { return name.starts_with("wal-"); });
        require(segment != files.end(), "durable segment");
        const auto wal = durable.read_file(Path("/wal") / *segment).value();
        constexpr std::size_t offset = 16 + 8; // Segment header, then record length and checksum.
        require(wal.size() == offset + expected.size() && wal.at(7) == std::byte{18} &&
                std::ranges::equal(std::span(wal).subspan(offset), expected), "WAL 18 player payload");
        const auto recovered = storage::WorldDirectory(durable, "/wal", id, rules, ns).recover().value().value();
        require(recovered.inputs == std::vector{input} && recovered.notes.empty(), "synced command survives a crash");

        const std::string legacy(identity_rules);
        storage::WorldDirectory old(fs, "/legacy", id, legacy, ns);
        old.checkpoint({id, legacy, 7, initial(), {}}).value();
        require(!old.append(input, true) && !old.last_tick(), "v13 refuses resume without advancing the log");
        old.append({1, {}}, true).value();
    }
}

CIRCUIT_TEST("avatar resume restores spectator presence from the last accepted move after a restart") {
    const Vec3 last{4.25, 1, 2.5};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        const auto state = initial();
        for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory(),
                                    runtime::server_engine_factory()}) {
            auto engine = factory(bundle, 7, {}, &state);
            Admissions admit;
            engine->advance(admit({ticket(1, {}, 0), PlayerPresence{key, spawn, true}}));
            const auto mixed = admit({PlayerMove{key, last, 80, -29, true, true}, PlayerMove{key, {199, 1, 1}, 37, 2},
                                      PlayerResume{key, 8}, PlayerResume{key, 9}, PlayerPresence{key, {}, false, false}});
            engine->advance(mixed);
            const auto bad = of_kind(engine->events(), TraceKind::command_rejected);
            require(bad.size() == 2 && bad[0].a == mixed[1].admission && bad[0].b == static_cast<unsigned>(ErrorCode::out_of_reach) &&
                    bad[1].a == mixed[3].admission && bad[1].b == static_cast<unsigned>(ErrorCode::invalid_argument),
                    "reject the invalid move and slot in order");
            auto expected = engine->player(key).value().avatar.value();
            require(expected.position == last && expected.held == 8 && expected.yaw == 80 && expected.pitch == -29 &&
                    expected.on_ground && expected.sprinting && expected.game_mode == 3 && engine->dump().level(ow).presences.empty(),
                    "offline spectator pose");
            const storage::Checkpoint base{id, std::string(player_rules), 7, engine->dump(), {}};
            const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(base), {.expected_entity_namespace = ns}).value();
            engine = factory(bundle, 7, {}, &saved.state);
            engine->advance(admit({PlayerResume{key, 8}}));
            ++expected.living.ticks_alive;
            const auto presence = engine->dump().level(ow).presences.at(0);
            require(engine->player(key)->avatar == expected && presence.player == key && presence.position == last &&
                    presence.spectator && presence.held == 8, "resume preserves spectator mode and pose");
        }
    }
}

CIRCUIT_TEST("avatar checkpoint collection preserves unrelated temporary files and refuses undecodable inputs") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto rules = std::string(player_rules);
        const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
        MemoryFilesystem fs;
        const Path root = "/history";
        storage::WorldDirectory directory(fs, root, id, rules, ns);
        const std::vector contents{std::byte{7}};
        for (const auto* name : {"notes.tmp", "wal-mine", "ckpt-old.tmp", "ckpt-00000000000000000042-0000000001.bin.tmp"})
            fs.write_file(root / name, contents).value();
        directory.checkpoint({id, rules, 0, initial(), {}}).value();
        for (const auto* name : {"notes.tmp", "wal-mine", "ckpt-old.tmp"})
            require(fs.read_file(root / name).value() == contents, "unrelated file");
        require(!fs.read_file(root / "ckpt-00000000000000000042-0000000001.bin.tmp"), "orphaned temporary file");
        const TickInput input{1, {{1, PlayerMove{key, spawn}, static_cast<DimensionId>(99)}}};
        require(!directory.append(input, true) && !directory.last_tick(), "invalid dimension never logged");
        require(!encode_replay({id, rules, 0, {input}, std::string(bundle.rules->block_registry)}), "invalid dimension in replay");
        directory.append({1, {}}, true).value();
    }
}

CIRCUIT_TEST("avatar death keeps inventory and experience together or drops items before experience") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        for (const bool keep : {false, true}) {
            for (const bool spectator : {false, true}) {
                const auto state = initial();
                auto actual = runtime::strict_engine_factory()(bundle, 7, {}, &state);
                auto expected = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
                Admissions admit;
                const auto step = [&](std::vector<CommandBody> batch) {
                    auto inputs = admit(std::move(batch));
                    actual->advance(inputs);
                    expected->advance(inputs);
                    require(actual->dump() == expected->dump() && actual->trace() == expected->trace() &&
                            actual->changes() == expected->changes() && actual->events() == expected->events() &&
                            actual->persistence() == expected->persistence(), "death tick");
                };
                step({ticket(1, {}, 0), SetGameRule{"keepInventory", keep}, PlayerPresence{key, spawn, spectator},
                      SetPlayerSlot{key, 36, {items::stone, 1}}, ChangeExperience{key, 1, true, true}});
                require(actual->player(key)->xp_level == 1, "level before death");
                step({PlayerHurt{key, 100, static_cast<std::uint8_t>(Harm::kill)}});
                const auto inv = actual->player(key).value();
                require(inv.avatar->living.dead && inv.slots[36].empty() == !keep && inv.xp_level == (keep ? 1 : 0), "death rules");
                if (!keep) require(actual->appearance(ow, {1}).value().item().stack.item == items::stone, "stack first");
                if (!keep && !spectator) require(actual->appearance(ow, {2}).value().orb().experience == 7, "experience at feet");
                require(actual->dump().next_entity_id == (keep ? 1u : spectator ? 2u : 3u), "birth count");
                step({});
                require(actual->player(key)->xp_level == inv.xp_level, "dead player not ticked");
            }
        }
    }
}

CIRCUIT_TEST("entity appearance is available after same-tick removal and expires on the next tick") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, identity_rules);
        const auto expected = circuit::entity::birth_identity(ns, {1}, [](Uuid) { return false; }).value().uuid;
        auto state = initial();
        const auto stack = named(items::stone, 3, "custom", 0, bundle.protocol);
        EngineRun run;
        for (const auto& factory : {run.factory(), runtime::server_engine_factory(),
                                    circuit::oracle::oracle_engine_factory()}) {
            auto e = factory(bundle, 8, {}, &state);
            Admissions admit;
            e->advance(admit({ticket(1, {}, 0)}));
            e->advance(admit({SpawnItem{spawn, {}, stack}, RemoveEntity{{1}}}));
            auto snapshot = e->appearance(ow, {1});
            require(snapshot && snapshot->uuid == expected && snapshot->item().stack == stack && snapshot->position == spawn &&
                    !e->entity(ow, {1}) && !e->appearance(nether, {1}), "retained appearance only");
            e->advance({});
            require(!e->appearance(ow, {1}) && snapshot->item().stack == stack, "one tick and owned");
        }
        run.finish_recovery("appearance_v13");
    }
}

CIRCUIT_TEST("avatar posture at the tick boundary survives restart, movement, disconnection and death") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        storage::Checkpoint point{id, std::string(player_rules), 7, initial(), {}};
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &point.state);
        auto server = runtime::server_engine_factory()(bundle, 7, {}, &point.state);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> batch = {}) {
            const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(point), {.expected_entity_namespace = ns}).value();
            auto restored = runtime::strict_engine_factory()(bundle, 7, {}, &saved.state);
            auto input = admit(std::move(batch));
            for (auto* engine : {oracle.get(), server.get(), restored.get()}) engine->advance(input);
            point.state = oracle->dump();
            require(server->dump() == point.state && restored->dump() == point.state &&
                    restored->trace() == oracle->trace() && server->events() == oracle->events() &&
                    restored->persistence() == oracle->persistence() && restored->changes() == oracle->changes(),
                    "continuous and restored avatar ticks agree");
            require(of_kind(server->events(), TraceKind::command_rejected).empty(), "accepted inputs");
        };
        const auto health = [&] { return server->player(key)->avatar->living.health; };
        constexpr BlockPos head{2, 2, 1}, feet{2, 1, 1}, next{3, 2, 1};
        constexpr Vec3 under{3.5, 1, 1.5};
        step({ticket(1, {}, 0), SetGameRule{"naturalRegeneration", 0}, PlayerPresence{key, spawn}, PlayerMode{key, 0}});
        // Client/drown: the new stone meets standing eyes once. A slot
        // selection in the same command batch must not hide that contact.
        step({place(head, blocks::stone()), place(next, blocks::stone()), PlayerResume{key, 2}});
        require(health() == 19, "the first hit precedes crawling");
        for (int i = 0; i < 12; ++i) step();
        step({PlayerMove{key, under, 0, 0, true}});
        require(health() == 19 && server->player(key)->avatar->position == under, "move beneath the next ceiling");
        step({PlayerPresence{key, {}, false, false}});
        step({PlayerResume{key, 0}});
        require(health() == 19, "rejoining beneath a ceiling retains the smaller shape");
        step({PlayerPresence{key, spawn}});
        require(health() == 18, "a teleport does not carry the old pose");
        step({place(head, blocks::air())});
        for (int i = 0; i < 10; ++i) step();
        step({place(head, blocks::stone()), place(feet, blocks::stone())});
        require(health() == 17, "stone at feet and head hurts immediately");
        for (int i = 0; i < 10; ++i) step();
        require(health() == 16, "complete obstruction hurts again after the cooldown");
        step({place(feet, blocks::air())});
        step({PlayerHurt{key, 1000, static_cast<std::uint8_t>(Harm::kill)}, PlayerRespawn{key, spawn}});
        require(health() == 19, "a new life begins standing");

        step({place(head, blocks::air()), SetGameRule{"fallDamage", 0}, PlayerPresence{key, {2.5, 11, 1.5}}});
        step({PlayerMove{key, spawn}});
        step({PlayerMove{key, spawn, 0, 0, true}});
        const auto sounds = of_kind(server->events(), TraceKind::player_hurt);
        require(health() == 19 && sounds.size() == 1 && sounds.front().c ==
                (static_cast<std::uint64_t>(Harm::fall) | hurt_event::sound_only | hurt_event::long_fall | hurt_event::big_fall),
                "a ten-block landing sounds without hurt or death when fallDamage is off");
        step({PlayerPresence{key, {2.5, 8, 1.5}}, PlayerMove{key, spawn}, PlayerMove{key, spawn, 0, 0, true}});
        const auto small = of_kind(server->events(), TraceKind::player_hurt);
        require(health() == 19 && small.size() == 1 && small.front().c ==
                (static_cast<std::uint64_t>(Harm::fall) | hurt_event::sound_only | hurt_event::long_fall),
                "a four-point landing makes the smaller sound");
        step({PlayerHurt{key, 7, static_cast<std::uint8_t>(Harm::fall)}});
        require(of_kind(server->events(), TraceKind::player_hurt).empty(), "no landing for a suppressed damage command");
    }
}

CIRCUIT_TEST("avatar history continues an airborne fall, starvation and lethal damage on the entity tick") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, player_rules);
        runtime::EngineOptions opt;
        opt.overworld_floor_y = 0;
        EngineRun run;
        auto make = run.factory();
        auto state = initial();
        Admissions admit;
        const auto check = [&](std::vector<CommandBody> commands) {
            storage::Checkpoint point{id, std::string(player_rules), 11, state, {}};
            const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
            auto actual = make(bundle, 11, opt, &saved.state);
            auto reference = circuit::oracle::oracle_engine_factory()(bundle, 11, opt, &state);
            auto inputs = admit(std::move(commands));
            actual->advance(inputs);
            reference->advance(inputs);
            state = reference->dump();
            require(actual->dump() == state && digest(state) == digest(actual->dump()) && actual->trace() == reference->trace() &&
                    actual->persistence() == reference->persistence() && actual->events() == reference->events() &&
                    actual->changes() == reference->changes(), "survival tick");
        };
        const auto avatar = [&]() -> PlayerAvatar& { return state.players.at(0).avatar.value(); };
        check({ticket(1, {}, 0), SetDifficulty{3}, PlayerPresence{key, {2.5, 8.5, 1.5}}, PlayerMode{key, 0},
               SetPlayerSlot{key, 36, {items::stone, 1}}});
        check({PlayerMove{key, {2.5, 3, 1.5}}});
        require(avatar().fall_distance == 5.5, "fall in progress");
        check({PlayerMove{key, spawn, 0, 0, true}});
        require(avatar().fall_distance == 0 && avatar().living.health == (bundle.protocol == 769 ? 17 : 16), "landing");
        require(avatar().food_timer == 1, "natural regeneration starts on landing");
        avatar().saturation = 0;
        avatar().exhaustion = 5;
        avatar().food = 1;
        check({});
        require(!avatar().food && avatar().food_timer == 2, "hunger before starvation continues the same timer");
        avatar().food_timer = 79;
        avatar().living.hurt_cooldown = 0;
        avatar().living.health = 1;
        check({});
        require(avatar().living.dead && state.levels.at(0).presences.empty() && state.next_entity_id == 2 &&
                state.players[0].slots[36].empty(), "entity phase kills and drops once");
        check({});
        require(state.next_entity_id == 2 && avatar().living.dead, "no further death");
        run.finish_recovery("player_survival_v14");
    }
}

CIRCUIT_TEST("adventure applies survival health and checks both block permissions at execution") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        runtime::EngineOptions options;
        options.overworld_floor_y = 0;
        storage::Checkpoint current{id, std::string(portal_rules), 9, initial(), {}};
        auto server = runtime::server_engine_factory()(bundle, 9, options, &current.state);
        auto reference = circuit::oracle::oracle_engine_factory()(bundle, 9, options, &current.state);
        ReplayLog log{id, std::string(portal_rules), 9, {}, std::string(bundle.rules->block_registry)};
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> bodies) {
            auto bytes = storage::encode_checkpoint(current);
            const auto restored = storage::decode_checkpoint(bytes, {.expected_entity_namespace = ns}).value();
            require(current == restored, "cold checkpoint");
            auto strict = runtime::strict_engine_factory()(bundle, 9, options, &restored.state);
            auto& input = log.ticks.emplace_back(current.state.time + 1, admit(std::move(bodies)));
            strict->advance(input.commands);
            server->advance(input.commands);
            reference->advance(input.commands);
            current.state = server->dump();
            require(reference->dump() == current.state && strict->dump() == current.state &&
                    strict->trace() == reference->trace() && server->events() == reference->events() &&
                    strict->changes() == reference->changes(), "server, restored strict and oracle");
            return of_kind(server->events(), TraceKind::command_rejected).size();
        };
        const auto avatar = [&] { return server->player(key).value().avatar.value(); };
        constexpr BlockPos lever{2, 1, 2}, lamp{3, 1, 2}, base{4, 1, 1};
        const PlayerMode adventure{key, 2, true};
        const PlayerUse toggle{key, 36, lever, Direction::up, Direction::north, Direction::north, false, true, 3, 3};
        auto build = toggle;
        build.pos = base;
        require(step({ticket(1, {}, 0), PlayerPresence{key, spawn}, SetPlayerSlot{key, 36, {items::stone, 3}}}) == 0,
                "start the column before the fixtures");
        require(step({place(lever, blocks::lever()), place(lamp, blocks::lamp()), place(base, blocks::stone())}) == 0,
                "loaded interaction targets");
        require(step({PlayerMode{key, 2}}) == 1 && avatar().game_mode == 1, "legacy tag remains invalid");
        require(step({PlayerMode{key, 0}, adventure, toggle, PlayerBreak{key, base, true}, build}) == 2,
                "interact, refuse break and placement");
        require(avatar().game_mode == 2 && server->block(ow, lamp) == blocks::lamp(true) &&
                server->block(ow, base) == blocks::stone() && server->block(ow, {4, 2, 1}) == blocks::air() &&
                server->player(key)->slots[36].count == 3, "block use is independent of item use");
        auto sneak = toggle;
        sneak.sneaking = true;
        auto stale = build;
        stale.survival = false;
        require(step({sneak, stale, PlayerBreak{key, base, false}}) == 3, "no bypass by sneaking or creative prediction");
        const PlayerUseItem pour{key, 36, {2.5, 2.62, 1.5}, 0, 90, 4.5, true, BlockHit{base, Direction::up}};
        require(step({SetPlayerSlot{key, 36, {items::water_bucket, 1}}, pour}) == 1 &&
                server->player(key)->slots[36].item == items::water_bucket &&
                server->block(ow, {4, 2, 1}) == blocks::air(), "no fluid placement from a cached hit");
        require(step({PlayerMove{key, {3.5, 1, 1.5}, 90, -20, true, true},
                      PlayerHurt{key, 4, static_cast<std::uint8_t>(Harm::fall)}}) == 0 &&
                avatar().exhaustion > 0 && avatar().living.health == 16, "survival exhaustion and damage");
        const auto permission = [&](std::uint16_t type) {
            // Both records refer to a single stone block. Protocol 769
            // has a tooltip bit and 772 has two empty matcher collections.
            std::vector<std::byte> value{std::byte{1}, std::byte{1}, std::byte{2}, std::byte{1},
                                         std::byte{0}, std::byte{0}};
            if (bundle.protocol == 769) value.push_back(std::byte{1});
            else value.resize(8);
            return ComponentPatch::make(bundle.protocol, {{type, std::move(value)}}, {}, {});
        };
        const ItemStack may_place{items::stone, 2, 0, permission(11)};
        const ItemStack may_break{items::diamond_pickaxe, 1, 0, permission(12)};
        const PlayerBreak mine{key, {4, 2, 1}, true};
        require(step({SetPlayerSlot{key, 36, may_place}, build, mine}) == 1 &&
                server->block(ow, mine.pos) == blocks::stone() && server->player(key)->slots[36].count == 1,
                "place permission consumes a block without granting break");
        require(step({SetPlayerSlot{key, 36, may_break}, SetPlayerSlot{key, 36, {items::stone, 1}}, mine}) == 1 &&
                server->block(ow, mine.pos) == blocks::stone(), "neither the previous hand nor the predicted tool authorizes a break");
        require(step({SetPlayerSlot{key, 36, may_break}, mine}) == 0 &&
                server->block(ow, mine.pos) == blocks::air() && server->player(key)->slots[36].damage == 1,
                "matching tool drops the block and incurs survival wear");
        require(step({PlayerMode{key, 0}, SetPlayerSlot{key, 36, {items::stone, 3}}, build}) == 0 &&
                server->block(ow, {4, 2, 1}) == blocks::stone() && server->player(key)->slots[36].count == 2,
                "same-tick switch to survival restores building");
        require(step({adventure, PlayerHurt{key, 1000, static_cast<std::uint8_t>(Harm::kill)}, PlayerRespawn{key, spawn}}) == 0 &&
                avatar().game_mode == 2 && !avatar().living.dead, "respawn preserves adventure");
        require(decode_replay(encode_replay(log).value()) == log, "adventure intent survives the journal");
    }
}
} // namespace

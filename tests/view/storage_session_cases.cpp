// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include "../../src/view/command_feedback.hpp"
#include "../../src/server/storage_edit.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <format>

namespace {
using namespace circuit;
using namespace circuit::test;
using Frames = std::vector<protocol::Bytes>;

CIRCUIT_TEST("storage declarations retain the release-specific command graph and restrict player copies to paths") {
    // Prune unimplemented branches from the two operator declarations.
    // Clear the terminal flag where a whole player record is unavailable.
    constexpr std::string_view hashes[2][2] = {
        {"ddd60dd03c1c53343675193334e78c2f2ca5fcc5bee5162bf5cc3fff01cf10c0",
         "bfa98b0780dd33dad4c9c5abf93160145f611bf080b36f54fea548ce940a8eca"},
        {"6fc5f699b3fc7eb8fa388359209b4608e42c54fabf9dfd8df5886f8da24c74bd",
         "255effe2421f3075ab6228ada254006764b5f391e29b7cc04e4558b12333fe92"}
    };
    constexpr view::ExtraCommands current{.effects = true, .spawnpoint = true, .recipes = true, .spectate = true,
        .attributes = true, .items = true, .clear = true, .default_mode = true, .give = true,
        .block_source = true, .block_target = true, .data = true, .player_data = true, .storage = true};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, player_rules);
        for (const auto& menu : {view::operator_menu(legacy, 2, true, true, current),
                                 view::operator_menu(bundle, 2, true, true, {.data = true, .player_data = true})})
            require(menu.help && !storage_commands(*menu.help), "storage stays hidden outside its command set");
        for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
            const auto menu = view::operator_menu(bundle, level, true, true, current);
            require(menu.help && storage_commands(*menu.help) &&
                    storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][level.has_value()],
                    "storage choices, suggestions, argument flags and shared tails");
            const auto usage = command_usage(*menu.help, "data modify storage audit:sample key insert 0");
            require(usage && *usage == std::vector<std::string>{
                "/data modify storage audit:sample key insert 0 from (entity|block|storage)",
                "/data modify storage audit:sample key insert 0 string (entity|block|storage)",
                "/data modify storage audit:sample key insert 0 value <value>"}, "ordered source choices");
        }
    }
}

struct StorageSession {
    avatar::Host host;
    view::Sessions sessions;
    net::ConnId bob;
    std::size_t observer{};

    explicit StorageSession(const char* version, const WorldDump* saved = nullptr, bool allowed = true,
                            bool enabled = true, bool entities = false)
        : host(version, portal_rules, saved, 0, false, {}, false, 2, false,
               [](const VersionBundle& bundle, std::uint64_t seed, runtime::EngineOptions options, const WorldDump* world) {
                   options.store_number = server::storage_edit::assign;
                   return runtime::server_engine_factory()(bundle, seed, options, world);
               }), sessions(host.bundle, [&] {
            view::Sessions::Config config{2, 2, 1, 64, 1000, avatar::start};
            config.allow_local_commands = allowed;
            if (allowed) {
                auto menu = view::operator_menu(host.bundle, 2, true, false,
                    {.items = true, .give = true, .block_source = true, .block_target = true,
                     .data = true, .player_data = true, .storage = enabled, .entity_data = entities});
                config.local_command_tree = host.out.share(menu.packet);
                config.command_help = menu.help;
            }
            return config;
        }(), host.queue) {
        sessions.restore(host.engine->dump());
        host.join();
        const auto other = host.network.connect(host.bundle.protocol);
        bob = other->id();
        host.network.admit({other, {protocol::Uuid{1, 6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        host.network.receive(bob, host.play("accept_teleportation").varint(1).take());
        tick();
        if (allowed) {
            host.command("gamemode creative");
            tick();
        }
        host.selected({host.packet("system_chat")});
        host.selected(bob, observer, {host.packet("system_chat")});
    }

    void process(const runtime::Engine& snapshot) {
        sessions.process(host.network, host.out, snapshot);
        host.out.flush();
    }
    void publish(const runtime::Engine& snapshot) {
        sessions.publish(snapshot, host.out);
        host.out.flush();
    }
    void tick(const runtime::Engine& snapshot) {
        process(snapshot);
        sessions.prepare_tick(snapshot);
        host.engine->advance(host.queue.drain());
        publish(*host.engine);
    }
    void tick() { tick(*host.engine); }
    Frames replies() {
        const int chat = host.packet("system_chat");
        require(host.selected(bob, observer, {chat}).empty(), "the other player receives no private feedback");
        return host.selected({chat});
    }
    void check(std::size_t count, std::string_view earlier, std::string_view later) {
        const auto result = replies();
        require(result.size() == count, "expected storage reply count");
        protocol::Writer bytes;
        for (const auto& packet : result) bytes.raw(packet);
        require(storage::sha256_hex(bytes.bytes()) == (host.bundle.protocol == 772 ? later : earlier),
                "private command replies in official order");
    }
};

constexpr auto seed = "data merge storage audit:sample {n:5,msg:\"hello world\",mark:1b,list:[1,2,3],box:{name:\"alpha\"}}";
constexpr auto query = "data get storage audit:sample n";
constexpr auto change = "data modify storage audit:sample n set value 17";

CIRCUIT_TEST("storage publishes pending reads and writes in command order and restores the last committed value") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        for (auto text : {seed, query, change, query}) h.command(text);
        session.process(*h.engine);
        require(h.queue.size() == 2 && h.engine->storage_snapshot().empty() && session.replies().empty(),
                "neither a write nor its dependent read publishes at admission");
        session.tick();
        session.check(4, "a62f00a34df228fe063e09c4e0b07308546cd903f865c4e0c43267891511c233",
                         "bf755d3ad03899cf126aefc068a567884bab76e1bd33d411856eaf242a612808");
        require(h.engine->storage_updates().size() == 2, "exactly two global assignments");
        h.command(query);
        session.process(*h.engine);
        const auto final = session.replies();
        const auto saved = h.engine->dump();
        StorageSession restart(version, &saved);
        restart.host.command(query);
        restart.process(*restart.host.engine);
        require(final.size() == 1 && restart.replies() == final && !restart.host.queue.size(), "restored read");
        for (bool allowed : {false, true}) {
            StorageSession hidden(version, &saved, allowed, false);
            hidden.host.command("data remove storage audit:sample n");
            hidden.tick();
            require(hidden.host.engine->storage_snapshot() == saved.command_storage, "guest and hidden command denied");
        }
    }
}

CIRCUIT_TEST("storage sources use the sender level and the last published state of one online player") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.queue.admit(place({11, -60, 6}, blocks::chest())).value();
        session.tick();
        h.command("item replace block 11 -60 6 container.0 with stone 5");
        session.tick();
        session.replies();
        for (auto source : {"from block 11 -60 6 Items[0].count", "string block 11 -60 6 Items[0].id 10",
                            "from block 11 -60 6 Items", "from block 12 -60 6 Items", "from entity bob Rotation",
                            "from entity bob Inventory", "from entity bob unknown", "from entity nobody Health",
                            "from entity @a Health", "string entity bob Dimension -9"}) {
            h.command("data modify storage audit:sample read set " + std::string(source));
            h.command("data get storage audit:sample read");
        }
        session.process(*h.engine);
        require(h.queue.size() == 6 && session.replies().empty(), "six writes, deferred errors and dependent reads");
        session.tick();
        session.check(21, "6b49db820305f6c19ded903a93921f2392138bff9fbb939d44be81420f1463d1",
                          "3340b18b9cb6416a2b871d9e57f187373556648ffdba8352e9e0719d494f7e2b");
    }
}

CIRCUIT_TEST("storage receipts are checked before frozen publication and cannot be delivered twice") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession test(version);
        auto& h = test.host;
        test.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto before = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &before);
        for (auto text : {seed, change}) {
            h.command(text);
            h.command(query);
            test.process(*baseline);
            auto commands = h.queue.drain();
            require(commands.size() == 1 && test.replies().empty(), "one pending storage operation");
            const auto outcome = h.engine->apply_command_prefix(commands);
            const auto reject = [&](auto receipt) {
                bool rejected = false;
                try { test.sessions.commit_prefix(commands, receipt); }
                catch (const std::logic_error&) { rejected = true; }
                require(rejected, "malformed storage receipt rejected");
            };
            auto bad = outcome;
            bad.command_storage.clear();
            reject(bad);
            bad = outcome;
            ++bad.command_storage.front().admission;
            reject(bad);
            bad = outcome;
            bad.command_storage.front().command.id = "foreign:entry";
            reject(bad);
            bad = outcome;
            bad.command_storage.front().result = std::unexpected(gameplay::StorageError::unchanged);
            reject(bad);
            test.sessions.commit_prefix(commands, outcome);
            test.publish(*baseline);
            require(test.replies().size() == 2 && h.engine->time() == before.time, "one frozen group");
            test.publish(*baseline);
            require(test.replies().empty(), "idle publication does not repeat storage replies");
        }
        h.engine->advance({});
        test.publish(*h.engine);
        require(h.engine->storage_updates().size() == 2 && test.replies().empty(), "final tick skips the prefix");
    }
}

CIRCUIT_TEST("global storage and scoreboard reads share an admission boundary across reconnects") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add A dummy");
        h.command(seed);
        h.command("scoreboard players set @s A 3");
        h.command(query);
        h.command("scoreboard players get @s A");
        h.command(change);
        h.command(query);
        session.tick();
        const auto result = session.replies();
        require(result.size() == 7 && result[4] == h.wire.system_chat(protocol::nbt::text("Alice has 3 [A]")) &&
                result[3] != result[6] && result[1] == result[5], "reads honor preceding writes on both projections");
        const auto old = h.id;
        h.command("data remove storage audit:sample n");
        h.command(query);
        h.network.leave(old);
        h.join();
        h.read = 0;
        session.tick();
        const Frames announcements{
            h.wire.system_chat(protocol::nbt::colored_text("Alice left the game", "yellow")),
            h.wire.system_chat(protocol::nbt::colored_text("Alice joined the game", "yellow"))
        };
        require(h.selected(session.bob, session.observer, {h.packet("system_chat")}) == announcements,
                "Bob sees only the public departure and return, in order");
        require(h.id.slot == old.slot && h.id.generation != old.generation && session.replies().empty(),
                "a later login cannot inherit the earlier reply");
        h.command(query);
        session.process(*h.engine);
        require(session.replies().size() == 1 && !h.queue.size(), "the completed removal survives the departure");
    }
}

CIRCUIT_TEST("storage execute conditions reproduce both official count sequences and wait for pending writes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command(R"(data merge storage sample:test {zero:0,empty:[],words:["a","a","b"],list:[{id:1,ok:1b},{id:2},{id:1,ok:1b}],nested:{"a b":1},numbers:[I;1,2,3],single:{x:4},phrase:""})");
        h.command("data merge storage example {list:[1]}");
        session.tick();
        require(session.replies().size() == 2 && h.engine->storage_snapshot().image().size() == 2, "two fixtures");
        const auto run = [&](StorageSession& s) {
            const auto pair = [&](std::string_view id, std::string_view path) {
                for (auto guard : {"if", "unless"})
                    s.host.command(std::format("execute {} data storage {} {}", guard, id, path));
                s.process(*s.host.engine);
            };
            for (auto path : {"zero", "absent", "empty", "empty[]", "words[]", "words[-1]", "list[].ok",
                              "list[{id:1}]", "list[{id:1b}]", "list[{ok:1b}].id", R"(nested."a b")", "numbers[]",
                              "numbers[-1]", "numbers[10]", "phrase", "single.x", "list[{id:1, ok:1b}]"})
                pair("sample:test", path);
            pair("sample:missing", "zero");
            pair("example", "list");
            s.check(38, "2ba03b3fa152742493ea7945343f946ef11daaec230db55f3e3161d1d6d16ae1",
                        "df8d6b6b98c617c8b399e3434b274748c384402b77eb0b8046432f6bcba928de");
            require(!s.host.queue.size(), "terminal conditions have no admissions");
        };
        run(session);
        const auto saved = h.engine->dump();
        StorageSession restored(version, &saved);
        run(restored);
        h.command("data modify storage example pending set value 1");
        h.command("execute if data storage example pending");
        h.command("data remove storage example pending");
        h.command("execute if data storage example pending");
        session.process(*h.engine);
        require(h.queue.size() == 2 && session.replies().empty(), "reads cannot overtake the write acknowledgement");
        session.tick();
        const auto frames = session.replies();
        require(frames.size() == 4, "both writes and reads publish once");
        protocol::Writer bytes;
        bytes.raw(frames[1]).raw(frames[3]);
        require(storage::sha256_hex(bytes.bytes()) == (h.bundle.protocol == 772
                    ? "116cce8caa4cf0a3d37b4ed538e765154fb92338bf4b7ca3e6e4e027daea45c4"
                    : "ef00869121f14241bc5653324d7d71111825307c7428199b6556e0184fae615f"),
                "each read sees exactly its admitted prefix");
        StorageSession gated(version, &saved, true, false);
        gated.host.command("execute unless data storage example pending run setblock 1 2 3 stone");
        gated.process(*gated.host.engine);
        require(!gated.host.queue.size(), "a hidden storage branch cannot authorize a write");
    }
}

CIRCUIT_TEST("execute data resolves the published actor and container before inverting a condition") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version, nullptr, true, true, true);
        auto& h = session.host;
        h.queue.admit(place({11, -60, 6}, blocks::chest())).value();
        h.queue.admit(place({12, -60, 6}, blocks::stone())).value();
        h.queue.admit(SpawnAnimal{AnimalSpecies::cow, {1.5, 8, 2.5}}).value();
        h.queue.admit(SpawnFish{.species = FishSpecies::cod, .position = {2.5, 8, 2.5},
                                .no_ai = true, .no_gravity = true, .from_bucket = true}).value();
        h.queue.admit(SetPlayerSlot{avatar::player, 37, {items::apple, 3}}).value();
        h.queue.admit(SetPlayerSlot{avatar::player, 41, {items::stick, 2}}).value();
        session.tick();
        h.command("item replace block 11 -60 6 container.0 with stone 4");
        session.tick();
        h.command("item replace block 11 -60 6 container.4 with sand");
        session.tick();
        session.replies();
        const auto baseline = h.engine->dump();
        const auto pair = [&](std::string_view target, std::string_view path) {
            for (auto guard : {"if", "unless"}) h.command(std::format("execute {} data {} {}", guard, target, path));
            session.process(*h.engine);
        };
        // Frozen official captures, 24 actor replies and 12 block replies
        // per release. Missing targets fail both tests. A missing child of
        // a readable source still satisfies the negative form.
        for (auto path : {"XpSeed", "Inventory[]", "Inventory[{Slot:5b}]", "Inventory[{Slot:2b}]"})
            pair("entity @s", path);
        for (auto path : {"Inventory", "Inventory[]"}) pair("entity bob", path);
        pair("entity absent", "Health");
        for (auto path : {"Health", "Color"}) pair("entity @n[type=cow]", path);
        for (auto path : {"FromBucket", "Tags"}) pair("entity @e[type=cod,limit=1]", path);
        pair("entity @n[type=skeleton]", "Health");
        session.check(24, "7b2ae77ab17f7086477b7344bca03024d917e4f9af04d983a5417c90578cb412",
                          "7356f3167067f28a95901e71118463b7b522e6ee17f99741bc1234a6a5bbdd32");
        for (auto path : {"Items[]", "Items[{Slot:4b}].id", "Items[3]"}) pair("block 11 -60 6", path);
        for (auto pos : {"block 13 -60 6", "block 12 -60 6", "block 4000 -60 6"}) pair(pos, "Items");
        session.check(12, "3fc84a23321af402c74fa64ecc1d4dc49de899a1673b66466d751f40fcbb6e8a",
                          "369d461e0d376ad1d83127177f5ca1f27cd81a9dcb7175369206ca324b11f1b9");
        for (auto command : {"execute positioned 11 -60 6 if data block ~ ~ ~ Items[]",
                             "execute as @a if data entity @s Inventory[]"}) {
            h.command(command);
            session.process(*h.engine);
            session.check(1, "2878a25acb6945d428815b3fd32c84a0c4af3ce3b411fbf80a9e3975a25642d7",
                             "e7b05c25fcb78f8114114d1ba5ad3e9a6171624a005ad5917a689d3f43d0a6c6");
        }
        for (auto target : {"entity @s Unknown", "entity @n[type=cow] Brain", "entity @e[type=cod] Tags",
                            "entity @a SelectedItem", "entity absent Health", "entity @n[type=arrow] pickup",
                            "block 12 -60 6 Items", "block 4000 -60 6 Items"}) {
            h.command(std::format("execute unless data {} run setblock 1 2 3 stone", target));
            session.process(*h.engine);
            require(!h.queue.size(), target);
        }
        require(h.engine->dump() == baseline, "the data probes are read only");
        // An open chest is readable and has no loot table.
        h.command("execute if data entity @s Health unless data entity @n[type=cod] Tags "
                  "unless data block 11 -60 6 LootTable "
                  "if data block 11 -60 6 Items[{Slot:4b}].id run setblock 1 2 3 stone");
        session.process(*h.engine);
        require(h.queue.size() == 1, "all operands were available before the write");
        h.command("execute unless data entity @s SelectedItem run setblock 1 2 3 glass");
        h.command("execute unless data block 11 -60 6 Items[7] run setblock 1 2 3 glass");
        session.process(*h.engine);
        require(h.queue.size() == 1, "unpublished changes never turn into a negative match");
    }
}

CIRCUIT_TEST("entity conditions count the live roster, typed targets and UUIDs across execute redirects") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version, nullptr, true, true, true);
        auto& h = session.host;
        h.queue.admit(SpawnAnimal{AnimalSpecies::cow, {-.5, 0, 3.5}}).value();
        h.queue.admit(SpawnAnimal{AnimalSpecies::cow, {5.5, 0, 4.5}}).value();
        h.queue.admit(SpawnFish{.species = FishSpecies::cod, .position = {0, 0, 3},
                                .no_ai = true, .no_gravity = true, .from_bucket = true}).value();
        session.tick();
        session.replies();
        const auto baseline = h.engine->dump();
        const auto& actors = baseline.overworld().entities;
        require(actors.size() == 3, "two cows and one cod");
        const auto uuid = actors.front().uuid;
        const auto pair = [&](std::string_view target) {
            for (auto guard : {"if", "unless"}) h.command(std::format("execute {} entity {}", guard, target));
            session.process(*h.engine);
        };
        for (auto token : {"@s", "@a[name=nobody]", "@a[limit=1]", "@e[type=cow]", "@e[type=minecraft:cow,limit=1]",
                           "@n[type=cow]", "@e[type=cod]", "@e[type=pig]", "@e[type=cow,distance=..4]",
                           "@e[type=cow,limit=1,distance=10..]"}) pair(token);
        pair(protocol::Uuid{uuid.high, uuid.low}.text());
        pair("00000001-0000-0002-0000-000300000009");
        pair("Alice");
        pair("absent");
        session.check(28, "6e5380b3e736ae3d30064fae97afb93c09c3ca41531ebcafe40f53561ac04c2a",
                          "fd0adf395fcb5bc872833e396622ed6aedda4a9bdcac2900b3a77868874507d1");
        h.command("execute as @a run execute if entity @s[name=Alice] run execute run execute if entity @e[type=cow]");
        h.command("execute positioned 6 0 4 run execute if entity @e[type=cow,distance=..1]");
        h.command("execute run execute as @a[name=noone] run execute if entity @a");
        session.process(*h.engine);
        session.check(2, "08610e930b5033638734975fb4518309358ef82eb9022988d77ed8daec8f9485",
                         "b04596e13e84326a4684139021de64681d337d887339d740393e670d60e7cc52");
        h.command("execute if entity 00000000-0000-0001-0000-000000000005");
        session.process(*h.engine);
        session.check(1, "01981bf23170bfddc17f59fd908defd8efaaafd04bd4262b26e12059980732a6",
                         "55ff23e300f9192961a8228383677b6727e1673713437d5228cec417b515634e");
        require(h.engine->dump() == baseline && !h.queue.size(), "terminal conditions never edit the world");
        h.command("execute unless entity absent run execute if entity @e[type=cow] run setblock 1 2 3 stone");
        session.process(*h.engine);
        require(h.queue.size() == 1, "an absent literal on the live roster has no matches");
        h.command("execute unless entity @e[type=pig] run setblock 1 2 3 glass");
        session.process(*h.engine);
        require(h.queue.size() == 1, "unpublished edits cannot satisfy a negative loaded-entity test");
    }
}

CIRCUIT_TEST("terminal biome tests distinguish a false condition, a missing column and vertical bounds") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        for (auto sample : {"0 0 0 plains", "0 0 0 desert", "4000 -60 0 plains", "0 -66 0 plains",
                            "0 320 0 plains", "0 0 0 :plains"})
            for (auto guard : {"if", "unless"})
                session.host.command(std::format("execute {} biome {}", guard, sample));
        session.process(*session.host.engine);
        session.check(12, "7620f2c71647f7e57354bf4507a195af30d96cd9d3dd109b827d01663904d1e2",
                          "322b13ece30f17cc1067da79c4dfe6e1df19dde18a5e6c86ab11845bb6cf13b6");
        for (auto sample : {"#x:missing", "x:missing"})
            for (auto guard : {"if", "unless"})
                session.host.command(std::format("execute {} biome 184 -52 12 {}", guard, sample));
        session.process(*session.host.engine);
        session.check(8, "60cb3abc6cc254810b95b37f49e4d003f5ed9ed7f0eef293d4b5f2ef47acb925",
                         "5f595f0293de1479e76165745932ea649235dbad8722b4e79aeef84e9aade3da");
    }
}

CIRCUIT_TEST("blocks conditions count masked air and compare container contents independently of position") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        for (auto x : {2, 6}) {
            h.queue.admit(place({x, 2, 4}, blocks::stone())).value();
            h.queue.admit(place({x + 1, 3, 5}, blocks::chest())).value();
        }
        h.queue.admit(place({9, 3, 5}, blocks::hopper())).value();
        h.queue.admit(place({10, 3, 5}, blocks::hopper())).value();
        session.tick();
        for (auto x : {3, 7}) {
            h.command(std::format("item replace block {} 3 5 container.1 with apple 3", x));
            session.tick();
        }
        session.replies();
        protocol::Writer bytes;
        const auto pair = [&](std::string_view region) {
            for (auto guard : {"if", "unless"}) h.command(std::format("execute {} blocks {}", guard, region));
            session.process(*h.engine);
            const auto replies = session.replies();
            require(replies.size() == 2 && !h.queue.size(), region);
            for (const auto& packet : replies) bytes.raw(packet);
        };
        const auto compare = [&] {
            pair("2 2 4 3 3 5 6 2 4 all");
            pair("3 3 5 2 2 4 6 2 4 masked");
        };
        compare();
        h.queue.admit(place({6, 3, 4}, blocks::glass())).value();
        session.tick();
        session.replies();
        compare();
        h.command("item replace block 7 3 5 container.1 with apple 4");
        session.tick();
        session.replies();
        compare();
        pair("2 3 4 2 3 4 6 3 4 masked");
        pair("2 3 4 2 3 4 6 3 4 all");
        pair("2 3 4 2 3 4 2 3 4 masked");
        pair("2 3 4 2 3 4 2 3 4 all");
        pair("2 2 4 2 2 4 4000 2 4 all");
        pair("4000 2 4 4000 2 4 2 2 4 all");
        pair("0 -64 0 40 -24 40 0 -64 0 all");
        const auto expected = h.bundle.protocol == 772
            ? "0a37d62ed83843b4792f07353aca6249985e0b27d5c0031473060e6e0e24234f"
            : "25373e265f4354776413fe9071a46e6e141ea027c6e92ecf2aac33f64707de7b";
        require(storage::sha256_hex(bytes.bytes()) == expected, "26 official all and masked replies");
        const auto state = h.engine->dump();
        for (auto target : {"9 3 5 9 3 5 10 3 5 all", "2 2 4 2 2 4 4000 2 4 masked",
                            "2 2 4 200 2 4 8 2 4 all", "2 2 4 2 3 4 2 319 4 all", "2 2 4 3 3 5 6 2 4 invalid"}) {
            h.command(std::format("execute unless blocks {} run setblock 1 7 3 glass", target));
            session.process(*h.engine);
            require(!h.queue.size(), target);
        }
        require(state == h.engine->dump(), "an unavailable region never changes the published state");
        h.command("execute unless blocks 2 2 4 3 3 5 6 2 4 masked run setblock 1 7 3 glass");
        session.process(*h.engine);
        require(h.queue.size() == 1, "the changed chest is a real mismatch even in masked mode");
        h.command("execute unless blocks 2 2 4 3 3 5 6 2 4 all run setblock 1 7 3 stone");
        session.process(*h.engine);
        require(h.queue.size() == 1, "pending writes cannot authorize an inverted comparison");
    }
}

CIRCUIT_TEST("stored scores follow the direct reply and do not echo silent assignments") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add A dummy");
        h.command("scoreboard players set @s A 7");
        session.tick();
        session.replies();
        const auto chat = [&](std::string_view text) { return h.wire.system_chat(protocol::nbt::text(std::string(text))); };
        h.command("execute store success score @s A run scoreboard players get @s A");
        h.command("scoreboard players get @s A");
        session.tick();
        require(session.replies() == Frames{chat("Alice has 7 [A]"), chat("Alice has 1 [A]")},
                "read the original value before writing success");
        h.command("execute store success score @s A run scoreboard players add @s A 5");
        h.command("scoreboard players get @s A");
        session.tick();
        require(session.replies() == Frames{chat("Scoreboard command result 6"), chat("Alice has 1 [A]")},
                "report the direct mutation once and wait for the silent overwrite");
        h.command("execute store result score @s A run scoreboard players set @a A 21");
        h.command("scoreboard players get @s A");
        h.command("scoreboard players get bob A");
        session.tick();
        require(session.replies() == Frames{chat("Scoreboard command result 42"), chat("Alice has 42 [A]"),
                                            chat("bob has 21 [A]")}, "the primary result covers only its own targets");
        session.publish(*h.engine);
        require(session.replies().empty(), "idle publication cannot repeat a stored result");
    }
}

CIRCUIT_TEST("execute store separates condition counts, skipped forks, zero successes and command errors") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version, nullptr, true, true, true);
        auto& h = session.host;
        h.queue.admit(SpawnAnimal{AnimalSpecies::cow, {-.5, 0, 3.5}}).value();
        h.queue.admit(SpawnAnimal{AnimalSpecies::cow, {5.5, 0, 4.5}}).value();
        h.queue.admit(SetPlayerSlot{avatar::player, 36, {items::apple, 4}}).value();
        h.queue.admit(SetPlayerSlot{avatar::player, 37, {items::apple, 5}}).value();
        h.command("scoreboard objectives add out dummy");
        h.command("scoreboard objectives add ok dummy");
        h.command("data merge storage probe:src {items:[{n:3},{n:5},{n:8}],v:1}");
        session.tick();
        session.replies();
        protocol::Writer packets;
        const auto check = [&](std::string_view command, int result, int success, std::size_t replies = 1) {
            h.command(command);
            session.tick();
            const auto answers = session.replies();
            require(answers.size() == replies, command);
            for (const auto& packet : answers) packets.raw(packet);
            const auto board = gameplay::Scoreboard::restore(h.engine->score_snapshot().image()).value();
            require(board.get({"T", "out"}) == result && board.get({"T", "ok"}) == success, command);
        };
        const auto pair = [&](std::string_view condition, int result, int success) {
            check(std::format("execute store result score T out store success score T ok {}", condition), result, success);
        };
        const auto verify = [&](std::string_view older, std::string_view newer) {
            require(storage::sha256_hex(packets.bytes()) == (h.bundle.protocol == 772 ? newer : older),
                    "both official stored scores and their private replies");
            packets = protocol::Writer{};
        };
        pair("if entity absent", 0, 0);
        pair("unless entity absent", 1, 1);
        pair("if entity @e[type=cow]", 2, 1);
        pair("unless entity @e[type=cow]", 0, 0);
        verify("c7bdfc8a991d6cfe95d9c57e92b3c18d88c14919944b8682b04dc0f7df26ac2a",
               "9307550aa55ff30e56719f4a3ec8911bf23f9ab8b78d726ee8a0ff899b4e1859");
        pair("if items entity @s hotbar.* apple", 9, 1);
        pair("unless items entity @s hotbar.* apple", 0, 0);
        pair("if data storage probe:src items[]", 3, 1);
        pair("if data storage probe:src absent", 0, 0);
        pair("unless data storage probe:src absent", 1, 1);
        pair("unless data storage probe:src items[]", 0, 0);
        verify("de56c6714b43e17b227dab34077a7b62a194d8e65d95f8f51d7f536271d874e5",
               "2d176eb435150783b3a3cfc9f9b63ba293b12132ec4d9927ec4fb94a1c7cbc61");
        pair("if biome ~ ~ ~ plains", 1, 1);
        pair("unless biome ~ ~ ~ plains", 0, 0);
        pair("if blocks 2 4 4 3 5 5 6 4 4 all", 8, 1);
        pair("if blocks 2 4 4 3 5 5 6 4 4 masked", 0, 1);
        pair("unless blocks 2 4 4 3 5 5 6 4 4 masked", 0, 0);
        verify("f282889b04948d47f0ca5d0db5a7b4f2faf6e7997a600a5ec630cd4bc28355e8",
               "6af16779d37168787770caf7b0dc53c1c136ffebe658ce872de8ec79ad30ea4d");
        const auto reset = [&] {
            h.command("scoreboard players set T out -99");
            h.command("scoreboard players set T ok -99");
            session.tick();
            session.replies();
        };
        reset();
        pair("if block 4000 0 0 glass", 0, 0);
        reset();
        pair("if blocks 0 -60 3 40 -20 43 1 -60 4 all", 0, 0);
        reset();
        check("execute store result score T missing run scoreboard players add T out 2", -99, -99);
        check("execute store result score @a[name=absent] out run scoreboard players add T out 2", -99, -99);
        verify("e14ce419d0691a029b4eb751baad593c81bdb5a98f394a63dab3821da46d4b2a",
               "90441b9238a2794ce410db0b02974734040594eee71de4149d2aef2638e4059f");
        check("execute store result score T out if entity absent run scoreboard players get @s out", -99, -99, 0);
        check("execute as @a[name=absent] store result score T out if entity @s", -99, -99, 0);
    }
}

CIRCUIT_TEST("frozen score stores publish one direct response and persist only the assignments and source") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add A dummy");
        h.command("scoreboard objectives add B dummy");
        h.command("scoreboard players set @s A 7");
        session.tick();
        session.replies();
        session.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto before = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &before);
        h.command("execute store result score @s A store success score @s B run scoreboard players add @s A 4");
        h.command("scoreboard players get @s A");
        h.command("scoreboard players get @s B");
        session.process(*baseline);
        const auto commands = h.queue.drain();
        require(commands.size() == 3 && session.replies().empty(), "all responses wait for commit");
        const auto outcome = h.engine->apply_command_prefix(commands);
        session.sessions.commit_prefix(commands, outcome);
        session.publish(*baseline);
        const auto chat = [&](std::string_view text) { return h.wire.system_chat(protocol::nbt::text(std::string(text))); };
        require(session.replies() == Frames{chat("Scoreboard command result 11"), chat("Alice has 11 [A]"),
                                            chat("Alice has 1 [B]")}, "the frozen command and its dependent lookups");
        session.publish(*baseline);
        require(session.replies().empty() && h.engine->time() == before.time, "idle publication is silent");
        h.engine->advance({});
        session.publish(*h.engine);
        require(session.replies().empty(), "the completed tick skips the published prefix");
        storage::Checkpoint point{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        StorageSession restart(version, &saved.state);
        restart.host.command("scoreboard players get @s A");
        restart.host.command("scoreboard players get @s B");
        restart.tick();
        require(restart.replies() == Frames{chat("Alice has 11 [A]"), chat("Alice has 1 [B]")},
                "restart restores the scores without replaying the command");
    }
}

protocol::nbt::Tag storage_root(avatar::Host& host) {
    view::StorageView storage;
    require(storage.restore(host.engine->storage_snapshot().image()).has_value(), "readable storage image");
    return storage.read("probe:dst").value();
}

CIRCUIT_TEST("entity executors read and store under their own identities in both live sessions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version, nullptr, true, true, true);
        auto& h = session.host;
        for (const auto& fish : {SpawnFish{.species = FishSpecies::cod, .position = {2, 1, 2}, .health = 2.75f,
                                          .no_ai = true, .no_gravity = true, .tags = {"left"}},
                                SpawnFish{.species = FishSpecies::cod, .position = {6, 1, 3}, .health = 1.25f,
                                          .no_ai = true, .no_gravity = true, .tags = {"right"}}})
            h.queue.admit(fish).value();
        session.tick();
        const auto initial = h.engine->dump();
        const auto left = initial.overworld().entities.at(0).uuid.text();
        const auto right = initial.overworld().entities.at(1).uuid.text();
        const auto execute = [&](std::string_view line) {
            h.command(line);
            session.tick();
            session.replies();
            return Scoreboard::restore(h.engine->score_snapshot().image()).value();
        };
        execute("scoreboard objectives add S dummy");
        execute("scoreboard objectives add R dummy");
        execute("data merge storage probe:dst {list:[]}");
        auto board = execute("execute as @e[type=cod] store result score @s S run data get entity @s Health");
        require(board.get({left, "S"}) == 2 && board.get({right, "S"}) == 1 && !board.get({"Alice", "S"}),
                "per-target result and holder");
        board = execute("execute store result score @s R as @n[type=cod] run data get entity @s Health");
        require(board.get({"Alice", "R"}) == 2 && !board.get({left, "R"}), "bind the target before changing the actor");
        board = execute("execute as @n[type=cod] store result score @s R as Alice run data get entity @s Health");
        require(board.get({left, "R"}) == 20, "an explicit player can take over after a nonplayer");
        board = execute("execute as @n[type=cod] store result score T R if entity @s[distance=..1]");
        require(board.get({"T", "R"}) == 0, "as retains the caller's origin");
        board = execute("execute as @n[type=cod] at @s store result score T R if entity @s[tag=left,distance=0]");
        require(board.get({"T", "R"}) == 1, "at switches to the entity position");
        board = execute("execute as " + right + " if score @s S matches 1 run scoreboard players add @s S 4");
        require(board.get({right, "S"}) == 5 && board.get({left, "S"}) == 2, "literal UUID resolution");
        board = execute("execute as @e[type=cod,scores={S=5}] if entity @s[type=!player] "
                        "run scoreboard players operation @s S += @n[type=cod] S");
        require(board.get({right, "S"}) == 7 && board.get({left, "S"}) == 2, "independent selector operands");
        board = execute("scoreboard players set @e[type=cod] S 9");
        require(board.get({left, "S"}) == 9 && board.get({right, "S"}) == 9, "direct multi-entity score command");
        board = execute("execute store result score T R run scoreboard players set @e[type=cod] S 6");
        require(board.get({"T", "R"}) == 12, "one stored total across both holders");
        board = execute("execute store result score @e[type=cod] S run scoreboard players get T R");
        require(board.get({left, "S"}) == 12 && board.get({right, "S"}) == 12, "store targets can be entity groups");
        board = execute("execute as @n[type=cod] unless data entity @s SelectedItem run scoreboard players set @s S 3");
        require(board.get({left, "S"}) == 3, "a cod has no selected item");
        board = execute("execute as @n[type=cod] unless items entity @s hotbar.* apple run scoreboard players set @s S 4");
        require(board.get({left, "S"}) == 4, "nor a hotbar");
        execute("execute as @e[type=cod,sort=nearest] run data modify storage probe:dst list append from entity @s Health");
        const auto root = storage_root(h);
        const auto* values = root.find("list");
        require(values && values->items().size() == 2 && values->items()[0].real() == 2.75 &&
                values->items()[1].real() == 1.25, "the ordered storage draft reads each real entity once");
        for (auto line : {"execute as @n[type=pig] run scoreboard players set @s S 1",
                          "execute store result score T R as @e[type=pig] run scoreboard players set @s S 2",
                          "execute as @n[type=cod] run data modify storage probe:dst bad set from entity @s Inventory",
                          "execute as @n[type=cod] if entity @s[type=player] run scoreboard players set @s S 5"}) {
            h.command(line);
            session.process(*h.engine);
            require(!h.queue.size(), line);
            session.replies();
        }
        require(h.engine->score_snapshot().image() == board.image() && storage_root(h) == root,
                "a missing actor or unavailable field never borrows the caller's data");
    }
}

CIRCUIT_TEST("execute store storage narrows numeric tags after scaling and distinguishes failure from skipped execution") {
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add sample dummy");
        h.command("scoreboard players set neg sample -7");
        h.command("scoreboard players set hi sample 2147483647");
        h.command("scoreboard players set low sample -2147483648");
        session.tick();
        session.replies();
        const auto check = [&](std::string_view type, std::string_view scale, std::string_view name, const Tag& expected) {
            const auto cmd = std::format("execute store result storage probe:dst out {} {} "
                                         "store success storage probe:dst ok byte 1 run scoreboard players get {} sample",
                                         type, scale, name);
            h.command(cmd);
            session.tick();
            const auto root = storage_root(h);
            require(session.replies().size() == 1 && root.find("out") && *root.find("out") == expected &&
                    root.find("ok") && *root.find("ok") == Tag::byte(1), cmd);
        };
        check("byte", "1.5", "neg", Tag::byte(-10));
        check("short", "-2.25", "neg", Tag::short_(15));
        check("float", "1.5", "neg", Tag::float_(-10.5f));
        check("double", "-2.25", "neg", Tag::double_(15.75));
        check("int", "3.5", "hi", Tag::int_(INT32_MAX));
        check("int", "3.5", "low", Tag::int_(INT32_MIN));
        check("byte", "3.5", "hi", Tag::byte(-1));
        check("short", "3.5", "low", Tag::short_(0));
        check("long", "3.5", "hi", Tag::long_(7516192764LL));
        check("long", "3.5", "low", Tag::long_(-7516192768LL));
        check("long", "5000000000", "hi", Tag::long_(INT64_MAX));
        check("long", "5000000000", "low", Tag::long_(INT64_MIN));
        h.command("execute store result storage probe:dst out int 3 store success storage probe:dst ok byte 1 "
                  "run scoreboard players get missing sample");
        h.command("execute store result storage probe:dst none int 1 unless entity @s run time query daytime");
        session.tick();
        const auto root = storage_root(h);
        require(root.find("out") && *root.find("out") == Tag::int_(0) && root.find("ok") &&
                *root.find("ok") == Tag::byte(0) && !root.find("none"), "failed leaf writes zeros, skipped guard does not");
    }
}

CIRCUIT_TEST("execute store storage preserves destination order and rolls back an entire rejected expansion") {
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add out dummy");
        h.command("scoreboard players set T out 7");
        h.command("data merge storage probe:dst {flag:1b,rows:[{x:1},{x:2}],a:[1,2,3],d:[B;2b,3b]}");
        session.tick();
        session.replies();
        h.command("execute store result storage probe:dst rows[{x:2}].q double 1.5 "
                  "store success storage probe:dst \"two words\".n int 3 store result storage probe:dst d[] double 1.5 if entity @a");
        h.command("execute store result storage probe:dst a[-1] int 3 store result storage probe:dst rows[].x int 1 if entity @a");
        h.command("execute store result storage probe:dst non[5] int 1 store result storage probe:dst fake[].x int 1 if entity @a");
        h.command("execute store result storage probe:dst flag byte 1 store result storage probe:dst flag.invalid int 1 if entity @s");
        h.command("execute store result storage probe:dst same int 3 store success storage probe:dst same double 4.5 if entity @s");
        h.command("execute if data storage probe:dst same store result score T out "
                  "store success storage probe:dst p int 3.5 run scoreboard players add T out 5");
        session.tick();
        const auto root = storage_root(h);
        const auto child = [](const Tag& tag, std::string_view name) -> const Tag& {
            const auto* found = tag.find(name);
            require(found, name);
            return *found;
        };
        const auto& rows = child(root, "rows").items();
        require(rows.size() == 2 && child(rows[0], "x") == Tag::int_(2) && child(rows[1], "x") == Tag::int_(2) &&
                child(rows[1], "q") == Tag::double_(3), "filter then wildcard");
        require(child(child(root, "two words"), "n") == Tag::int_(3) && child(root, "d") == Tag::byte_array({3, 3}) &&
                child(root, "a").items().back() == Tag::int_(6), "quoted keys and typed list and array destinations");
        require(child(root, "non").items().empty() && child(child(root, "fake").items().at(0), "x") == Tag::int_(2) &&
                child(root, "flag") == Tag::byte(1), "intermediate creation, no-op and incompatible scalar parent");
        const auto board = gameplay::Scoreboard::restore(h.engine->score_snapshot().image()).value();
        require(child(root, "same") == Tag::double_(4.5) && child(root, "p") == Tag::int_(3) &&
                board.get({"T", "out"}) == 12, "ordered repeated target and mixed score and storage");
        session.replies();
        for (auto modifier : {"store result storage probe:dst temp int 2 store result storage probe:dst huge float 9999999999999999999999999999999999999999",
                              "store success storage probe:dst temp byte 1e0", "store result storage probe:dst temp int +1",
                              "store success storage probe:dst temp string 1", "store result storage :Bad temp int 1",
                              "store result storage probe:dst bad[ int 2"}) {
            h.command(std::format("execute {} run scoreboard players add T out 2", modifier));
            session.process(*h.engine);
            require(!h.queue.size() && session.replies().size() == 1, "rejected before any score or storage admission");
        }
        h.command("execute if data storage probe:dst temp run scoreboard players add T out 1");
        session.tick();
        require(root == storage_root(h) && gameplay::Scoreboard::restore(h.engine->score_snapshot().image()).value()
                    .get({"T", "out"}) == 12, "no leaked pending value after a rejected store");
    }
}

CIRCUIT_TEST("frozen storage assignment has one primary reply and reopens without a duplicate write") {
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add A dummy");
        h.command("scoreboard players set @s A 7");
        session.tick();
        session.replies();
        session.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto before = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &before);
        h.command("execute store result storage probe:dst n double 0.5 run scoreboard players add @s A 4");
        h.command("data get storage probe:dst n");
        session.process(*baseline);
        const auto commands = h.queue.drain();
        require(commands.size() == 2 && session.replies().empty(), "replies wait for storage publication");
        const auto outcome = h.engine->apply_command_prefix(commands);
        session.sessions.commit_prefix(commands, outcome);
        session.publish(*baseline);
        const auto answers = session.replies();
        require(answers.size() == 2 && answers.front() == h.wire.system_chat(protocol::nbt::text("Scoreboard command result 11")),
                "only the direct mutation and its dependent query emit a reply");
        h.engine->advance({});
        session.publish(*h.engine);
        require(session.replies().empty() && h.engine->storage_updates().size() == 1, "one storage change");
        storage::Checkpoint point{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        StorageSession restart(version, &saved.state);
        restart.host.command("data get storage probe:dst n");
        restart.tick();
        const auto root = storage_root(restart.host);
        require(restart.replies() == Frames{answers.back()} && root.find("n") && *root.find("n") == Tag::double_(5.5),
                "restored numeric value and reply");
    }
}

CIRCUIT_TEST("execute stores data get values, UTF-16 text lengths, materialized collection sizes and known failures") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version, nullptr, true, true, true);
        auto& h = session.host;
        h.queue.admit(SpawnAnimal{AnimalSpecies::cow, {-.5, 0, 3.5}}).value();
        h.queue.admit(place({11, -60, 6}, blocks::chest())).value();
        h.command("scoreboard objectives add out dummy");
        h.command("scoreboard objectives add ok dummy");
        h.command("data merge storage probe:src {n:-3.25d,b:3b,s:300s,i:10001,l:4294967297L,m:-4294967297L,"
                  "t:9.75f,d:7.25d,text:\"猫🌏\",list:[1,3,8],compound:{z:6,x:0},empty:[]}");
        h.command("data merge storage probe:src {bytes:[B;1b,2b,3b,4b],ints:[I;4,5],longs:[L;8L],wide:3000000000d}");
        session.tick();
        h.command("item replace block 11 -60 6 container.1 with apple 4");
        session.tick();
        session.replies();
        const auto read = [&](std::string_view from, int result, int success = 1) {
            const auto cmd = std::format("execute store result score T out store success score T ok run data get {}", from);
            h.command(cmd);
            session.tick();
            const auto board = gameplay::Scoreboard::restore(h.engine->score_snapshot().image()).value();
            const auto answers = session.replies();
            require(answers.size() == 1 && board.get({"T", "out"}) == result && board.get({"T", "ok"}) == success, cmd);
        };
        const auto storage = [&](std::string_view path, int value, int success = 1) {
            read(std::format("storage probe:src {}", path), value, success);
        };
        read("storage probe:src", 1);
        read("storage probe:none", 1);
        read("storage probe:none n", 0, 0);
        storage("n", -4);
        storage("n 1.5", -5);
        storage("b", 3);
        storage("s", 300);
        storage("i", 10001);
        storage("l", INT32_MAX);
        storage("m", INT32_MAX);
        storage("t", 9);
        storage("d", 7);
        storage("d -1.5", -11);
        storage("text", 3);
        storage("text 2", 0, 0);
        storage("list", 3);
        storage("list[]", 0, 0);
        storage("list[-1]", 8);
        storage("compound", 2);
        storage("empty", 0);
        storage("bytes", 4);
        storage("ints", 2);
        storage("longs", 1);
        storage("wide", INT32_MAX);
        storage("absent", 0, 0);
        storage("n 0", 0);
        storage("n .5", -2);
        storage("n -2.5", 8);
        storage("wide 2", INT32_MAX);
        read("entity @s Health", 20);
        read("entity @s Health 2.5", 50);
        read("entity nobody Health", 0, 0);
        read("entity @n[type=cow] Health", 10);
        read("entity @n[type=cow] Health -2.5", -25);
        read("entity @n[type=cow] Pos", 3);
        read("block 11 -60 6 Items", 1);
        read("block 11 -60 6 Items[0].count 0.5", 2);
        read("block 12 -60 6 Items", 0, 0);
        read("block 4000 -61 6 Items", 0, 0);
        for (auto source : {"storage probe:src n 1e3", "storage probe:src list[0]trailing",
                            "entity @s", "entity @s UnmodeledField", "entity @e[type=cow] Health",
                            "block 11 -60 6 UnknownProperty", "storage invalid:ID list"}) {
            h.command(std::format("execute store result storage probe:dst leak int 1 run data get {}", source));
            session.process(*h.engine);
            require(!h.queue.size() && !session.replies().empty(), source);
        }
    }
}

CIRCUIT_TEST("data get result stores freeze their source before writing through to a later condition") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("data merge storage probe:dst {n:7.25d}");
        session.tick();
        session.replies();
        h.command("data get storage probe:dst n");
        session.process(*h.engine);
        const auto original = session.replies();
        h.command("execute store result storage probe:dst n long 2 run data get storage probe:dst n");
        h.command("execute if data storage probe:dst n store result storage probe:dst new int 1 run data get storage probe:dst n");
        h.command("execute store result storage probe:dst miss int 2 run data get storage probe:dst unknown");
        session.tick();
        const auto replies = session.replies();
        const auto root = storage_root(h);
        require(original.size() == 1 && std::ranges::count(replies, original.front()) == 1 && replies.size() == 3,
                "the first reply still carries the original data value");
        using protocol::nbt::Tag;
        require(root.find("n") && *root.find("n") == Tag::long_(14) && root.find("new") && *root.find("new") == Tag::int_(14) &&
                root.find("miss") && *root.find("miss") == Tag::int_(0), "each read uses its own admission prefix");
    }
}

CIRCUIT_TEST("stored placement commits mixed callbacks once, in order, without a data pack or a running clock") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add values dummy");
        h.command("scoreboard objectives add ok dummy");
        h.queue.admit(place({4, 5, 3}, blocks::glass())).value();
        session.tick();
        session.replies();
        session.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto before = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &before);
        constexpr auto fill = "execute store result score @s values store success score @s ok "
                              "store result storage probe:dst n double 0.5 run fill 1 5 3 8 5 3 glass";
        h.command(fill);
        h.command("scoreboard players get @s values");
        h.command("data get storage probe:dst n");
        session.process(*baseline);
        const auto commands = h.queue.drain();
        require(commands.size() == 1 && session.replies().empty(), "no optimistic placement counts");
        const auto outcome = h.engine->apply_command_prefix(commands);
        require(outcome.placements.size() == 1 && outcome.placements.front().result.changed == 7 &&
                outcome.placements.front().result.storage.size() == 1, "one admitted fill, seven changes");
        const auto reject = [&](runtime::CommandPrefix bad) {
            bool rejected{};
            try { session.sessions.commit_prefix(commands, bad); }
            catch (const std::logic_error&) { rejected = true; }
            require(rejected, "reject malformed placement prefix before sending any replies");
        };
        auto bad = outcome;
        bad.placements.clear();
        reject(bad);
        bad = outcome;
        ++bad.placements.front().admission;
        reject(bad);
        bad = outcome;
        bad.placements.front().result.storage.clear();
        reject(bad);
        bad = outcome;
        ++bad.events.back().b;
        reject(bad);
        bad = outcome;
        bad.placements.front().command.stores.pop_back();
        reject(bad);
        session.sessions.commit_prefix(commands, outcome);
        session.publish(*baseline);
        const auto answers = session.replies();
        using namespace view::command_feedback;
        const auto expected = numeric_arguments("commands.fill.success", {7}, h.bundle.protocol == 772);
        require(answers.size() == 3 && answers.front() == h.wire.system_chat(expected) &&
                answers[1] == h.wire.system_chat(protocol::nbt::text("Alice has 7 [values]")),
                "command, score and storage feedback wait for the actual change count");
        session.publish(*baseline);
        require(session.replies().empty() && h.engine->time() == before.time, "no repeat on a frozen poll");
        h.engine->advance({});
        session.publish(*h.engine);
        require(session.replies().empty(), "thaw does not report a placement twice");
        storage::Checkpoint image{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(image)).value();
        StorageSession restart(version, &saved.state);
        restart.host.command("data get storage probe:dst n");
        restart.tick();
        using protocol::nbt::Tag;
        const auto root = storage_root(restart.host);
        require(restart.replies() == Frames{answers.back()} && root.find("n") && *root.find("n") == Tag::double_(3.5),
                "restart sees exactly the value queried immediately after the frozen fill");
        restart.host.command(fill);
        restart.host.command("scoreboard players get @s values");
        restart.host.command("scoreboard players get @s ok");
        restart.tick();
        const auto repeated = restart.replies();
        const auto zero = storage_root(restart.host);
        require(repeated == Frames{h.wire.system_chat(red_line(translated("commands.fill.failed"))),
                                   h.wire.system_chat(protocol::nbt::text("Alice has 0 [values]")),
                                   h.wire.system_chat(protocol::nbt::text("Alice has 0 [ok]"))} &&
                zero.find("n") && *zero.find("n") == Tag::double_(0),
                "unchanged blocks execute failure callbacks without echoing nested assignments");
    }
}

CIRCUIT_TEST("stored fill failure messages distinguish unloaded corners, illegal heights and too many blocks") {
    using namespace view::command_feedback;
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add values dummy");
        session.tick();
        session.replies();
        const auto failure = [&](std::string_view bounds, Tag message) {
            h.command("execute store result score @s values store success storage probe:dst ok byte 1 run fill " +
                      std::string(bounds) + " glass");
            h.command("scoreboard players get @s values");
            session.tick();
            const auto root = storage_root(h);
            require(session.replies() == Frames{h.wire.system_chat(red_line(std::move(message))),
                                               h.wire.system_chat(protocol::nbt::text("Alice has 0 [values]"))} &&
                    root.find("ok") && *root.find("ok") == Tag::byte(0),
                    "failure feedback precedes the score read and both callbacks receive zero");
        };
        failure("1 5 3 30000000 5 3", translated("argument.pos.unloaded"));
        failure("1 320 3 1 320 3", translated("argument.pos.outofworld"));
        failure("0 0 0 15 128 15", numeric_arguments("commands.fill.toobig", {32768, 33024},
                                                     h.bundle.protocol == 772));
    }
}

CIRCUIT_TEST("stored placement sees previous groups, preserves fork targets and never expands a fill into callbacks") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add n dummy");
        session.tick();
        session.replies();
        h.command("execute store result score one n run fill 1 4 1 8 4 1 glass");
        h.command("execute store result score two n run fill 4 4 1 11 4 1 glass");
        h.command("execute as @a store result score @s n run setblock 1 5 1 stone");
        session.tick();
        require(h.engine->placement_updates().size() == 4, "two regions and two player branches");
        auto board = gameplay::Scoreboard::restore(h.engine->score_snapshot().image()).value();
        const auto first = board.get({"Alice", "n"}), second = board.get({"bob", "n"});
        require(board.get({"one", "n"}) == 8 && board.get({"two", "n"}) == 3 &&
                first && second && *first + *second == 1 && *first != *second, "count only actual changes per actor");
        require(session.replies().size() == 3, "forked failure is silent");
        h.command("execute store result storage probe:dst n int 2 store success storage probe:dst n int 7 "
                  "run setblock 1 5 1 glass");
        session.tick();
        const auto original = storage_root(h);
        require(original.find("n") && *original.find("n") == protocol::nbt::Tag::int_(7),
                "callbacks to the same field run in declaration order");
        auto denied = StorageSession(version, nullptr, false);
        denied.host.command("execute store result storage probe:dst n int 1 run setblock 1 5 1 stone");
        denied.tick();
        require(denied.host.engine->placement_updates().empty() &&
                denied.host.engine->dump().command_storage.image().empty(), "disabled commands cannot mutate the world");
    }
}

CIRCUIT_TEST("execute stores observe the changed storage, retain failed edits and survive a frozen prefix") {
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("scoreboard objectives add changed dummy");
        h.command(R"(data merge storage probe:dst {xs:[1,2,2,4],aa:[I;1,2,3],name:"word"})");
        session.tick();
        session.replies();
        h.command("execute store result score @s changed store result storage probe:dst xs int 10 "
                  "run data remove storage probe:dst xs[]");
        session.tick();
        auto root = storage_root(h);
        const auto board = gameplay::Scoreboard::restore(h.engine->score_snapshot().image()).value();
        require(board.get({"Alice", "changed"}) == 4 && root.find("xs") && *root.find("xs") == Tag::int_(40) &&
                session.replies().size() == 1, "the callback replaces the array after observing its removal count");
        h.command("execute store result storage probe:dst name int 10 run data modify storage probe:dst name set value 7");
        h.command("execute store success storage probe:dst ok byte 1 run data modify storage probe:dst name set value 10");
        h.command("execute store result storage probe:dst typed int 1 run data modify storage probe:dst aa[0] set value 1.0d");
        session.tick();
        root = storage_root(h);
        require(root.find("name") && *root.find("name") == Tag::int_(10) && root.find("ok") &&
                *root.find("ok") == Tag::byte(0) && root.find("typed") && *root.find("typed") == Tag::int_(1) &&
                session.replies().size() == 3, "a replacement is visible before both following commands");
        session.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto before = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &before);
        h.command("execute store result storage probe:dst n int 1 run data modify storage probe:dst list insert 1 value 8");
        h.command(R"(execute store success storage probe:dst k byte 1 run data modify storage probe:dst aa[] set value "x")");
        h.command("data get storage probe:dst list");
        session.process(*baseline);
        const auto commands = h.queue.drain();
        require(commands.size() == 4 && session.replies().empty(), "two failed edits still change their parent values");
        const auto outcome = h.engine->apply_command_prefix(commands);
        session.sessions.commit_prefix(commands, outcome);
        session.publish(*baseline);
        require(session.replies().size() == 3, "each failed mutation and the later read have one private message");
        session.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        // As in World::read_engine, readers use the last closed tick until advance.
        session.tick(*baseline);
        require(session.replies().empty(), "consuming committed writes cannot send another private message");
        root = storage_root(h);
        require(root.find("n") && *root.find("n") == Tag::int_(0) && root.find("k") && *root.find("k") == Tag::byte(0) &&
                root.find("list") && *root.find("list") == Tag::list(protocol::nbt::TagType::end) &&
                root.find("aa") && *root.find("aa") == Tag::int_array({}), "retained changes and zero results");
        storage::Checkpoint image{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(image)).value();
        StorageSession restart(version, &saved.state);
        require(storage_root(restart.host) == root, "the checkpoint retains the exact failed-write state");
    }
}

CIRCUIT_TEST("storage mutation sources use the current actor and reject unavailable fields before any callback") {
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        StorageSession session(version);
        auto& h = session.host;
        h.command("execute store result storage probe:dst n int 1 run data modify storage probe:dst hp set from entity @s Health");
        h.command("execute store success storage probe:dst ok byte 1 run data modify storage probe:dst name "
                  "set string storage probe:dst hp 0 2");
        session.tick();
        const auto result = storage_root(h);
        require(result.find("hp") && *result.find("hp") == Tag::float_(20) && result.find("n") &&
                *result.find("n") == Tag::int_(1) && result.find("name") && *result.find("name") == Tag::string("20") &&
                result.find("ok") && *result.find("ok") == Tag::byte(1), "obtain the string after the first assignment");
        h.command("execute store success storage probe:dst hidden byte 1 run data modify storage probe:dst copy "
                  "set from entity @s UnsupportedField");
        h.command("execute if data storage probe:dst missing store success storage probe:dst skipped byte 1 "
                  "run data remove storage probe:dst hp");
        session.tick();
        require(storage_root(h) == result && h.engine->storage_updates().empty(),
                "unknown fields never become failed lookups and skipped branches have no callbacks");
        StorageSession disabled(version, nullptr, true, false);
        disabled.host.command("execute run data merge storage probe:dst {bad:1}");
        disabled.tick();
        require(disabled.host.engine->storage_snapshot().empty(), "execute cannot bypass disabled command storage");
    }
}
} // namespace

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/contracts/equippable.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("the player item declaration retains both complete player command graphs") {
    constexpr std::string_view hashes[2][4] = {
        {
            "fd6f20ec54c5cab59b2f4616fe12be55e35487be6a83aa92dbce99593adeda6c",
            "d8d89f6c76f3ed7eb6da2f2a06e3312d764ea3e60e142ff69fcd496790c61f1c",
            "1763acb664374ee5ad0c9fa4e515a7f8d7d85ef4ce784e8c5dfcb1f5fe6edb86",
            "4989c920c9365b73c2c96175bcc5de0ea9c3387636e21c067947c8a16b23d2c8"
        },
        {
            "203a8b0c417d3e28184fc371858fdd3ca9956111bc9fd0ee17c55a055582c050",
            "947fec9966f8c405b047c07cc72a05d46d368136dce90aece39d193242dce9b8",
            "72f15f3876002a01df1f724641c725b7cdf11dc9ae021da6502867fdee63ec74",
            "8d46c9a448c661f9e26c4e824219cdbe802d0a35aac9e7932abda44786648a6e"
        }
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto hidden = view::operator_menu(bundle, level, true, true, {.effects = true, .spawnpoint = true});
                const auto menu = view::operator_menu(bundle, level, true, true,
                    {.effects = true, .spawnpoint = true, .recipes = true, .spectate = true, .attributes = true, .items = true});
                require(!item_commands(*hidden.help) && item_commands(*menu.help) &&
                        command_usage(*menu.help, "item replace entity bob hotbar.0") && !command_usage(*hidden.help, "item"),
                        "item help only when declared");
                require(storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][2 * (rules == portal_rules) + level.has_value()],
                        "both editions, with and without difficulty and v15 declarations");
            }
        }
    }
}

CIRCUIT_TEST("the clear declaration retains both complete player command graphs") {
    constexpr std::string_view hashes[2][4] = {
        {
            "67b7b11945f77778656e1513680b373eab2bcf2127dc07eb4261a66dc3e8de04",
            "30175998d6aa8f06e6cf58a937d3307ed4a442d3cbb0439cec309a9e96714c57",
            "e08e6583bc49bef2be85ccddea0d61d9468fa23754daf748c8f384d81166deb2",
            "ec8ea603235441a27aa140a8d6b4ca54350cf6d0fe5d6d5825ca1da53623b118"
        },
        {
            "c810df281e03c6e414736f99b1fa97dcd8501a2a9e0465b2142b7f2c221a71d0",
            "909281a25a180451f09dcc1013fa045e3377fe7fc8d66102c2c03c69f7aa7db1",
            "1be5cafdb5c2b5b6ab09ec5153a445dd0088d9e985183a7c5ea7d0e122a33d3f",
            "fc8f2296f5ce197efdae9e601aa4a9421343175a3cf86f5a5e16e478779bd2d2"
        }
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto hidden = view::operator_menu(bundle, level, true, true, {.effects = true, .spawnpoint = true});
                const auto menu = view::operator_menu(bundle, level, true, true,
                    {.effects = true, .spawnpoint = true, .recipes = true, .spectate = true, .attributes = true, .items = true, .clear = true});
                require(!clear_command_enabled(*hidden.help) && clear_command_enabled(*menu.help) &&
                        command_usage(*menu.help, "clear bob stick") && !command_usage(*hidden.help, "clear"),
                        "clear help only when declared");
                require(storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][2 * (rules == portal_rules) + level.has_value()],
                        "both editions, with and without difficulty and v15 declarations");
            }
        }
    }
}

CIRCUIT_TEST("item predicates distinguish menu indices, command slots and multi-slot reads") {
    gameplay::PlayerInventory inv{};
    inv.slots[36] = {items::coal, 12};
    inv.slots[44] = {items::stick, 7};
    inv.slots[9] = {items::stick, 2};
    inv.slots[35] = {items::stick, 3};
    inv.slots[5] = {items::iron_helmet, 1};
    inv.slots[8] = {items::iron_boots, 1};
    inv.slots[45] = {items::stick, 7};
    inv.ender[26] = {items::stick, 8};
    for (int version : {769, 772}) {
        const auto& tables = *protocol::ContentTables::for_protocol(version);
        const auto count = [&](std::string_view slots, std::string_view item) {
            const auto range = server::parse_item_slots(slots, version == 772).value();
            const auto predicate = server::parse_item_predicate(item, tables).value();
            return range.count(inv, 8, predicate.bind(nullptr).value()).value();
        };
        require(count("weapon", "stick") == 7 && count("weapon.*", "*[count=7]") == 14 &&
                count("hotbar.*", "*") == 19 && count("hotbar.0", "stick") == 0, "held slot and both hands");
        require(count("inventory.*", "stick") == 5 && count("inventory.26", "minecraft:stick[minecraft:count=3]") == 3 &&
                count("container.9", "*") == 2 && count("enderchest.*", "*") == 8, "personal slot index spaces");
        require(count("armor.*", "*") == 2 && count("armor.feet", "iron_boots") == 1 &&
                count("armor.head", "iron_helmet") == 1, "armor indices run in reverse menu order");
        require(count("container.*", "*") == 24 && count("container.36", "*") == 0 &&
                count("container.53", "*") == 0 && count("armor.body", "*") == 0,
                "unbacked slots are empty and never address the hotbar, armor or offhand");
        const auto weapon = server::parse_item_slots("weapon.mainhand", true).value();
        require(!weapon.count(inv, 9, {}) && !server::parse_item_predicate("#probe:a", tables)->bind(nullptr),
                "unavailable input is distinct from a zero match");
        for (auto slots : {"weapon.0", "hotbar.09", "hotbar.9", "inventory.27", "enderchest.27", "container.54",
                           "armor", "armor.saddle", "*"})
            require(!server::parse_item_slots(slots, version == 772), slots);
        for (auto item : {"stick[count=]", "stick[count=0]", "stick[count=257]", "stick[count=7][count=7]",
                          "minecraft:stick[damage=2]", "stick[]", "test:no_item", "#!", ""})
            require(!server::parse_item_predicate(item, tables), item);
    }
}

struct ItemCommandSession {
    Host h;
    view::Sessions sessions;
    std::array<net::ConnId, 3> peers{};
    std::array<std::size_t, 3> reads{};
    protocol::Writer transcript;
    int chat, slot;

    explicit ItemCommandSession(const char* version, bool authorized = true, bool enabled = true, bool verified = false,
                                bool clearing = false, std::shared_ptr<const server::ServerData> data = {}, bool give = false,
                                bool block_source = false, bool block_target = false, bool data_query = false,
                                bool player_data = false, bool spawnpoint = false, const WorldDump* saved = nullptr)
        : h(version, portal_rules, saved), sessions(h.bundle, [&] {
            view::Sessions::Config config{8, 2, 1, 64, 1000, start};
            // These clients never answer; a slow run must not time them out.
            config.keep_alive_timeout = std::chrono::hours(1);
            config.allow_local_commands = authorized;
            config.data = std::move(data);
            if (clearing) config.tool_seed = 72;
            if (authorized) {
                auto menu = view::operator_menu(h.bundle, 2, true, false, {.spawnpoint = spawnpoint,
                                                                      .items = enabled, .clear = clearing, .give = give,
                                                                      .block_source = block_source, .block_target = block_target,
                                                                      .data = data_query, .player_data = player_data});
                config.local_command_tree = h.out.share(menu.packet);
                config.command_help = menu.help;
            }
            return config;
        }(), h.queue), chat(h.packet("system_chat")), slot(h.packet("container_set_slot")) {
        sessions.restore(h.engine->dump());
        auto join = [&](std::string uuid, std::string name, bool trusted = false) {
            auto connection = h.network.connect(h.bundle.protocol);
            h.network.admit({connection, {uuid, name, trusted, {}}, "en_us", 2, 127, 1});
            h.network.receive(connection->id(), h.play("accept_teleportation").varint(1).take());
            return connection->id();
        };
        peers[0] = h.id = join("40f5db53-a47a-33ee-b1f6-db0e20deded4", "alice");
        peers[1] = join("8e289159-2034-3a16-96b9-9fa637848b3b", "bob");
        peers[2] = join("f88bed65-b990-367d-b3e9-47d677a8dda4", "carol", verified);
        advance();
        if (authorized) {
            h.command("gamemode creative");
            advance();
        }
        collect();
    }
    void process() {
        sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
    }
    void advance() {
        process();
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    }
    PlayerKey key(int peer) const { return sessions.find(peers.at(peer))->key(); }
    ItemStack stack(int peer, int index) const { return h.engine->player(key(peer))->slots.at(index); }
    using Results = std::array<std::vector<Bytes>, 4>;
    Results collect() {
        Results packets;
        for (int i = 0; i < 3; ++i) {
            for (auto& packet : h.selected(peers[i], reads[i], {chat, slot})) {
                if (protocol::open_packet(packet)->id == slot) packets[i + 1].push_back(std::move(packet));
                else packets[0].push_back(std::move(packet));
            }
        }
        return packets;
    }
    void run(std::string_view command, int peer = 0) {
        h.network.receive(peers[peer], h.play("chat_command").string("item replace entity " + std::string(command)).take());
        process();
        if (h.queue.size()) {
            require(collect() == Results{}, "await the simulation verdict before acknowledging a write");
            advance();
        }
        for (int i = 0; i < 3; ++i) {
            auto offset = reads[i];
            if (i != peer) require(h.selected(peers[i], offset, {chat}).empty(), "reply only to command source");
        }
        // One group for the source's full response packets, then each
        // recipient's personal slots including the menu and state IDs.
        for (const auto& group : collect()) {
            transcript.i32(static_cast<int>(group.size()));
            for (const auto& packet : group) transcript.string(storage::sha256_hex(packet));
        }
    }
    // Preserve the order between slots and replies on each connection.
    void record(std::string_view command, int peer = 0) {
        h.network.receive(peers[peer], h.play("chat_command").string(command).take());
        process();
        if (command.ends_with(" 0") || command.starts_with("help ") || command.starts_with("execute "))
            require(!h.queue.size(), "queries never enqueue a mutation");
        if (h.queue.size()) {
            require(collect() == Results{}, "no change or confirmation before a verdict");
            advance();
        }
        for (int i = 0; i < 3; ++i) {
            const auto packets = h.selected(peers[i], reads[i], {chat, slot});
            transcript.i32(static_cast<int>(packets.size()));
            for (const auto& packet : packets) transcript.string(storage::sha256_hex(packet));
        }
    }
    void check(std::string_view earlier, std::string_view later) {
        require(storage::sha256_hex(transcript.take()) == (h.bundle.protocol == 772 ? later : earlier),
                "the complete command replies and each player's slot updates match");
        transcript = protocol::Writer{};
    }
};

CIRCUIT_TEST("item conditions use the settled inventories of the selected actors and reject stale or hidden sources") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto cannot_write = [](ItemCommandSession& test, std::string_view text) {
            const auto first = test.h.queue.next_admission();
            test.h.command(text);
            test.process();
            require(first == test.h.queue.next_admission(), text);
        };
        ItemCommandSession guest(version, false), hidden(version, true, false), outside(version, true, true, true);
        for (auto* test : {&guest, &hidden, &outside})
            cannot_write(*test, "execute unless items entity @a hotbar.* * run setblock 1 2 3 stone");
        ItemCommandSession test(version);
        auto& h = test.h;
        test.run("bob hotbar.0 with stick 3");
        test.run("carol hotbar.1 with stick 4");
        const auto query = "execute if items entity @a hotbar.* stick";
        cannot_write(test, query);
        auto packets = test.collect();
        require(packets[0].size() == 1 && packets[1].empty() && packets[2].empty() && packets[3].empty(),
                "a read does not refresh or modify the inventory");
        require(test.stack(1, 36).count == 3 && test.stack(2, 37).count == 4, "read-only selector");
        h.command("item replace entity bob hotbar.0 with coal");
        test.process();
        require(h.queue.size() == 1, "one unconfirmed equipment change");
        cannot_write(test, "execute if items entity bob weapon stick run setblock 1 2 3 stone");
        cannot_write(test, "execute unless items entity @a hotbar.* coal run setblock 1 2 3 stone");
        test.advance();
        test.collect();
        h.command("execute as @a if items entity @s hotbar.* stick[count=4] run setblock 1 2 3 stone");
        h.command("execute if items entity Bob weapon coal unless items entity @s weapon.* coal run setblock 4 2 3 glass");
        test.process();
        const auto records = h.queue.drain();
        require(records.size() == 2 && contracts::get<SetBlock>(records[0].body).pos == BlockPos{1, 2, 3} &&
                contracts::get<SetBlock>(records[1].body).pos == BlockPos{4, 2, 3}, "fresh reads after publication");
    }
}

CIRCUIT_TEST("both inventory condition forms preserve slot counts, branch feedback and diagnostics") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession guest(version, false, true, false, true);
        guest.record("execute if items entity @s hotbar.* *", 1);
        guest.check("614ffae7e6b31fec9005007169e781890024be35da018be3743520a149393061",
                   "2940eb365fa745cf4191b45e955782ea18f66a50e4b25abd72ca66d72b63b600");

        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        data->recipe_book.reset();
        ItemCommandSession test(version, true, true, false, true, data);
        test.record("execute if items entity @a hotbar.* *");
        test.record("execute unless items entity @a hotbar.* *");
        test.record("execute if items entity @s inventory.* stick");
        test.record("execute unless items entity @s inventory.* stick");
        test.check("a467f66dad94f9b645b683aae1db7027b078de59242a6fcf8ea3d141ee0694f7",
                   "47f78a3100f8d62aa327ba0658f002aa3a6decdda8c8981252a74335c898ab00");
        test.record("item replace entity bob hotbar.0 with stick 7");
        test.record("item replace entity bob hotbar.2 with stick 3");
        test.record("item replace entity bob hotbar.8 with coal 6");
        test.record("item replace entity bob inventory.0 with oak_planks 9");
        test.record("item replace entity bob inventory.26 with stick 4");
        test.record("item replace entity bob weapon.offhand with stick 5");
        test.record("item replace entity bob armor.feet with iron_boots");
        test.record("item replace entity bob armor.chest with iron_chestplate");
        test.record("item replace entity bob armor.head with stick 2");
        test.record("item replace entity carol inventory.26 with stick 17");
        test.record("item replace entity alice hotbar.0 with stick 1");
        test.check("429704f167ccfca07c7a91b20573ced1e970795e32eb546c4e9bf58f74b03f84",
                   "f5f596e3953ac301fe29fc3fd96e2fe3da137ccda112e9fecef441a6a3bc6de7");
        test.record("execute if items entity bob hotbar.* stick");
        test.record("execute unless items entity bob hotbar.* stick");
        test.record("execute if items entity bob inventory.* stick");
        test.record("execute unless items entity bob inventory.* stick");
        test.record("execute if items entity bob inventory.* #minecraft:planks");
        test.record("execute unless items entity bob inventory.* #minecraft:planks");
        test.record("execute if items entity bob hotbar.0 *");
        test.record("execute unless items entity bob hotbar.0 *");
        test.record("execute if items entity bob weapon stick");
        test.record("execute unless items entity bob weapon stick");
        test.record("execute if items entity bob weapon.mainhand stick");
        test.record("execute unless items entity bob weapon.mainhand stick");
        test.record("execute if items entity bob weapon.offhand stick");
        test.record("execute unless items entity bob weapon.offhand stick");
        test.record("execute if items entity bob weapon.* stick");
        test.record("execute unless items entity bob weapon.* stick");
        test.record("execute if items entity bob armor.* *");
        test.record("execute unless items entity bob armor.* *");
        test.record("execute if items entity bob armor.head stick");
        test.record("execute unless items entity bob armor.head stick");
        test.record("execute if items entity bob armor.feet *");
        test.record("execute unless items entity bob armor.feet *");
        test.record("execute if items entity bob enderchest.* *");
        test.record("execute unless items entity bob enderchest.* *");
        test.record("execute if items entity BOB inventory.26 stick");
        test.record("execute unless items entity BOB inventory.26 stick");
        test.record("execute if items entity bob hotbar.* *[count=3]");
        test.record("execute unless items entity bob hotbar.* *[count=3]");
        test.record("execute if items entity bob hotbar.* minecraft:stick[count=7]");
        test.record("execute unless items entity bob hotbar.* minecraft:stick[count=7]");
        test.record("execute if items entity bob weapon.* *[minecraft:count=5]");
        test.record("execute unless items entity bob weapon.* *[minecraft:count=5]");
        test.record("execute if items entity @a hotbar.* stick");
        test.record("execute unless items entity @a hotbar.* stick");
        test.record("execute if items entity @a inventory.* stick");
        test.record("execute unless items entity @a inventory.* stick");
        test.record("execute if items entity @s weapon.mainhand stick");
        test.record("execute unless items entity @s weapon.mainhand stick");
        test.record("execute if items entity @a[name=!bob] inventory.* *");
        test.record("execute unless items entity @a[name=!bob] inventory.* *");
        test.record("execute if items entity bob hotbar.* stick[count=2]");
        test.record("execute unless items entity bob hotbar.* stick[count=2]");
        test.check("d9f8dc24fdfa43ff50dd732cc4584e1bdce832299a6468bdf208d95b532aa2fc",
                   "d7253f6d1edca14634d8014dddfe431fa558d4ca4eada1c63f64ddcf6ec855a5");
        test.record("execute if items entity @a[name=nobody] inventory.* *");
        test.record("execute unless items entity @a[name=nobody] inventory.* *");
        test.record("execute if items entity Nobody hotbar.* *");
        test.record("execute unless items entity Nobody hotbar.* *");
        test.check("d00730b7ab5018a9e893b02cf3f4e84299184a56b1f69986ca43c06651958473",
                   "3474b50de55102ff8821fab7ab0915cc2c488fb933c0c9492f1ece891a1629a7");
        test.record("execute if items entity bob container.* *");
        test.record("execute unless items entity bob container.* *");
        test.record("execute if items entity bob container.0 stick");
        test.record("execute unless items entity bob container.0 stick");
        test.record("execute if items entity bob container.9 *");
        test.record("execute unless items entity bob container.9 *");
        test.record("execute if items entity bob container.36 *");
        test.record("execute unless items entity bob container.36 *");
        test.record("execute if items entity bob container.40 *");
        test.record("execute unless items entity bob container.40 *");
        test.record("execute if items entity bob container.41 *");
        test.record("execute unless items entity bob container.41 *");
        test.record("execute if items entity bob container.53 *");
        test.record("execute unless items entity bob container.53 *");
        test.record("execute if items entity bob armor.body *");
        test.record("execute unless items entity bob armor.body *");
        test.record("execute if items entity bob hotbar.* air");
        test.record("execute unless items entity bob hotbar.* air");
        test.record("execute if items entity bob inventory.27 *");
        test.record("execute unless items entity bob inventory.27 *");
        test.record("execute if items entity bob armor.saddle *");
        test.record("execute unless items entity bob armor.saddle *");
        test.record("execute if items entity bob enderchest.26 *");
        test.record("execute unless items entity bob enderchest.26 *");
        test.record("execute if items entity bob inventory.* #absent:tag");
        test.record("execute unless items entity bob inventory.* #absent:tag");
        test.record("execute if items entity bob inventory.* probe:missing");
        test.record("execute unless items entity bob inventory.* probe:missing");
        test.record("execute if items entity bob * *");
        test.record("execute unless items entity bob * *");
        test.record("execute if items entity @e[type=player] inventory.* stick");
        test.record("execute unless items entity @e[type=player] inventory.* stick");
        test.check("31184379273d4e1a3e64224a8625e2eb8dfb2308442597c438c00dc169b0df78",
                   "8ecc6422fede5b9d15f9bc50b33808603d8ceb88d44b6a9065a0ffe237c16d5f");
        test.record("execute as @a if items entity @s hotbar.* stick");
        test.record("execute as @a unless items entity @s hotbar.* stick");
        test.check("6e82058a2cc9d1092f5dc6ed8ec962d68972c1f56bdb7cdbca7433359fa9d3dd",
                   "03b424ef29a181e8a0201cabdac840655bb6977236e59e94accbc117a3d6ca02");
        test.record("execute as bob if items entity @s weapon.* *");
        test.record("execute as bob at carol if items entity @s inventory.* *");
        test.record("execute if items entity bob hotbar.* * if items entity carol inventory.* *");
        test.check("8827a5fa1eae924728ff008cdd720a83700485af1a13d61ef5ebf898fed773fb",
                   "c18acfd3331a0237445fc2ea074217a92db24a7294f6ef44293e3679bb5a7537");
        test.record("execute if items entity @a[name=nobody] inventory.* * run time query daytime");
        test.record("execute unless items entity @a[name=nobody] inventory.* * run time query daytime");
        test.record("execute unless items entity Nobody inventory.* * run time query daytime");
        test.check("6db65fd59fd356f6729140571b5bcd6bb3b83492a16e1bf0a3884442fc3c8a0e",
                   "6db65fd59fd356f6729140571b5bcd6bb3b83492a16e1bf0a3884442fc3c8a0e");

        // The last result depends on the current world clock. Compare
        // with the same read at this tick, without advancing either way.
        test.h.command("execute if items entity @a hotbar.* stick run time query daytime");
        test.process();
        const auto result = test.collect();
        test.h.command("time query daytime");
        test.process();
        require(!test.h.queue.size() && result[0].size() == 1 && result == test.collect(),
                "a successful group condition runs its action exactly once");
    }
}

CIRCUIT_TEST("item replacement preserves the observed player slots, copy semantics and feedback") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition);
        test.run("Nobody hotbar.0 with stone");
        test.run("bob hotbar.1 from entity Nobody weapon.mainhand");
        test.run("bob hotbar.1 from entity @a weapon");
        test.run("@s weapon from entity @s hotbar.1");
        test.run("bob");
        test.run("bob unknown with diamond");
        test.run("bob hotbar. with iron_ingot");
        test.run("bob hotbar.9 with stone");
        test.run("bob inventory.27 with stone");
        test.run("bob inventory.03 with stone");
        test.run("bob Armor.Chest with stone");
        test.run("bob hotbar.2 from entity @s bad");
        test.run("bob armor.chest");
        test.run("bob hotbar.1 with");
        test.run("bob hotbar.1 with test:missing");
        test.run("bob hotbar.1 with BAD");
        test.run("bob hotbar.1 with stone 65");
        test.run("bob hotbar.1 with iron_sword 2");
        test.run("bob hotbar.1 with stone 0");
        test.run("bob hotbar.1 with stone -3");
        test.run("bob hotbar.1 with stone +1");
        test.run("bob hotbar.1 with stone x");
        test.run("bob hotbar.1 with stone 1.5");
        test.run("bob hotbar.1 with stone 1 extra");
        test.run("bob hotbar.2 with stone 2147483647");
        test.run("bob hotbar.2 with stone 2147483648");
        test.check("c12df004eda6400206f4354f1c04f682d0cada0e6a272a3b12536b14f2f5e7dd",
                   "8ce3b513c3347990b642080e04605bd01c1ab0bd9dc04e3d9467f11813455c0a");
        test.run("bob hotbar.0 with minecraft:stick 3");
        test.run("bob hotbar.0 with stick 3");
        test.run("bob hotbar.1 with minecraft:stone");
        test.run("@s weapon.mainhand with diamond 2");
        test.run("bob weapon.offhand from entity @s weapon");
        test.run("@s weapon from entity @s weapon");
        test.run("carol weapon from entity BOB weapon.mainhand");
        test.run("bob armor.body with iron_ingot");
        test.run("bob horse.saddle with saddle");
        test.run("bob armor.head with iron_helmet");
        test.run("bob armor.chest with minecraft:iron_chestplate");
        test.run("bob armor.legs with iron_leggings");
        test.run("bob armor.feet with iron_boots");
        test.run("bob armor.head with stick 2");
        test.run("bob armor.feet with stone");
        test.run("bob container.0 with diamond 9");
        test.run("bob container.9 with diamond 10");
        test.run("bob container.35 with diamond 11");
        test.run("bob container.36 with diamond 12");
        test.run("bob hotbar.2 from entity carol enderchest.7");
        test.run("bob container.0 from entity carol container.36");
        test.run("@a hotbar.8 with minecraft:apple 7");
        test.run("@a[name=!alice] inventory.26 from entity alice hotbar.8");
        test.run("@a[name=bob,limit=1] inventory.0 with minecraft:stick 42");
        test.run("@a inventory.1 with cobblestone 64");
        test.run("@a inventory.1 with air");
        test.run("@a inventory.1 with minecraft:air");
        test.run("@a inventory.26 from entity bob hotbar.3");
        test.run("@s weapon.offhand from entity alice weapon.mainhand");
        test.check("413dbb1f8ccfe7caaa4e687b52df7738b4853001ecd378e840fc8dc654278b38",
                   "6cf68d923a62afd4a222e3526602e2781836659dbd5b6fed6094fe8e00b230dd");
        require(test.stack(1, 6) == ItemStack{items::iron_chestplate, 1} &&
                test.stack(1, 8) == ItemStack{items::iron_boots, 1} &&
                test.stack(1, 5) == ItemStack{items::stick, 2}, "head and worn armor use different filters");
        require(test.stack(0, 45) == ItemStack{items::diamond, 2} && test.stack(2, 35).empty(),
                "copy a stack to the off hand and copy an empty slot to clear a destination");
        for (int i = 0; i < 9; ++i)
            test.run("bob hotbar." + std::to_string(i) + " with stick " + std::to_string(i + 15));
        for (int i = 0; i < 27; ++i)
            test.run("bob inventory." + std::to_string(i) + " with coal " + std::to_string(i + 10));
        test.check("08e5651998e41092fb074f24223c17f21fddcbbd77665a831a308bdc50d287ea",
                   "abd2d65999d3f925b683f86edc7079d6083d11accd9666588f1e2b631d36c1f7");
        for (int i = 0; i < 9; ++i)
            require(test.stack(1, i + 36) == ItemStack{items::stick, static_cast<std::uint8_t>(i + 15)}, "hotbar index");
        for (int i = 0; i < 27; ++i)
            require(test.stack(1, i + 9) == ItemStack{items::coal, static_cast<std::uint8_t>(i + 10)}, "inventory index");
    }
}

CIRCUIT_TEST("item replacement rejects unauthorized, unavailable and unrepresentable writes before admission") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession guest(edition, false);
        guest.run("@s hotbar.0 with minecraft:stick 3", 1);
        guest.run("alice armor.chest from entity @s hotbar.0", 1);
        guest.check("007942bc2ef26d92916e077385c07bb2f51119b136879b52d2e6b9625105fa7d",
                   "e27e03034d068629e9b50e48aa2c6fd874e7ee6102f4d2dae01fe1b7a1b05be4");
        const auto group = "item replace entity @a hotbar.0 with stick";
        ItemCommandSession hidden(edition, true, false);
        hidden.h.command(group);
        hidden.process();
        require(!hidden.h.queue.size() && hidden.collect() == ItemCommandSession::Results{}, "old menu unchanged");
        ItemCommandSession external(edition, true, true, true);
        external.h.command(group);
        external.process();
        require(external.collect()[0].size() == 1 && !external.h.queue.size(), "no partial group with trusted profile");

        ItemCommandSession test(edition);
        auto reject = [&](std::string_view command) {
            const auto first = test.h.queue.next_admission();
            test.h.command(command);
            test.process();
            require(test.h.queue.next_admission() == first && !test.collect()[0].empty(), "rejected before any write");
        };
        reject("item replace entity @a player.cursor with coal");
        reject("item replace entity bob enderchest.27 with diamond");
        reject("item replace entity bob hotbar.3 with stick[max_stack_size=8]");
        reject("item replace entity bob hotbar.3 from entity @s hotbar.0 test:no");
        test.h.queue.admit(SetPlayerSlot{test.key(1), 36, {items::iron_sword, 1, 1}}).value();
        reject("item replace entity @a hotbar.0 from entity bob weapon");
        test.advance();
        test.collect();
        reject("item replace entity @a hotbar.0 from entity bob weapon");
        test.h.queue = CommandQueue{2, test.h.queue.next_admission()};
        reject(group);
        require(test.h.queue.size() == 0 && test.stack(1, 36).damage == 1, "failed group preserves every slot");
    }
}

CIRCUIT_TEST("interior and final personal ender slots can be copied without a chest window") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition);
        test.h.command("item replace entity bob enderchest.0 with diamond 4");
        test.advance();
        const auto original = test.h.engine->player(test.key(1))->ender[0];
        require(original.count == 4 && test.h.engine->player(test.key(0))->ender[0].empty(),
                "only the chosen player's ender inventory changed");
        test.h.command("item replace entity @a enderchest.26 from entity bob enderchest.0");
        test.advance();
        for (int i = 0; i < 3; ++i) {
            require(test.h.engine->player(test.key(i))->ender.back() == original, "three independent copies");
            require(test.stack(i, hotbar_first).empty(), "personal storage is not part of the hotbar");
        }
        test.h.command("item replace entity bob enderchest.0 with air");
        test.advance();
        const auto inv = test.h.engine->player(test.key(1));
        require(inv && inv->ender[0].empty() && inv->ender.back() == original, "clear just the source");
    }
}

CIRCUIT_TEST("frozen slot assignments compare at the verdict and retain later changes to the same target") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition);
        auto& h = test.h;
        test.run("bob hotbar.0 with stick");
        const auto pending = [&] {
            test.sessions.ticking({20, true}, view::Sessions::TickNotice::none, h.out);
            h.command("item replace entity bob hotbar.0 with stick");
            test.process();
            test.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(test.collect() == ItemCommandSession::Results{}, "no reply during a frozen publication");
            test.sessions.ticking({20, false}, view::Sessions::TickNotice::none, h.out);
        };
        pending();
        test.advance();
        const auto same = test.collect();
        require(same[0].size() == 1 && same[2].empty(), "a repeated assignment confirms without duplicating its slot");
        pending();
        h.command("item replace entity bob hotbar.0 with coal");
        test.advance();
        const auto other = test.collect();
        require(other[0].size() == 2 && other[2].size() == 1 && test.stack(1, 36) == ItemStack{items::coal, 1},
                "a subsequent change supersedes the duplicate");
        const auto old = test.peers[1];
        h.command("item replace entity bob hotbar.0 with coal");
        test.process();
        h.network.leave(old);
        const auto fresh = h.network.connect(h.bundle.protocol);
        h.network.admit({fresh, {"8e289159-2034-3a16-96b9-9fa637848b3b", "bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(fresh->id(), h.play("accept_teleportation").varint(1).take());
        test.peers[1] = fresh->id();
        test.reads[1] = 0;
        test.advance();
        const auto result = test.collect();
        const auto is_reply = [](const Bytes& packet) {
            return std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()).contains("commands.item.");
        };
        require(old.generation != fresh->id().generation && old.slot == fresh->id().slot &&
                std::ranges::count_if(result[0], is_reply) == 1 && test.stack(1, 36) == ItemStack{items::coal, 1},
                "the old target can leave while the operator still gets the verdict");
    }
}

CIRCUIT_TEST("item replacements remain committed after disconnect without handing off their confirmation") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition);
        auto& h = test.h;
        h.command("item replace entity bob weapon.offhand with apple 5");
        test.process();
        require(h.queue.size() == 1 && test.collect() == ItemCommandSession::Results{}, "write awaits its tick");
        h.network.leave(h.id);
        auto other = h.network.connect(h.bundle.protocol);
        h.network.admit({other, {"40f5db53-a47a-33ee-b1f6-db0e20deded4", "alice", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(other->id(), h.play("accept_teleportation").varint(1).take());
        require(h.id.slot == other->id().slot && h.id.generation != other->id().generation, "fresh connection");
        test.advance();
        require(test.stack(1, offhand_slot) == ItemStack{items::apple, 5}, "the accepted write still applies");
        std::size_t seen{};
        for (const auto& packet : h.selected(other->id(), seen, {test.chat}))
            require(!std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()).contains("commands.item."),
                    "no private confirmation on a new connection");
    }
}

CIRCUIT_TEST("clear preserves individual packet order for limited and unlimited removal, testing and help") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession guest(version, false, true, false, true);
        guest.record("clear", 1);
        guest.record("clear alice", 1);
        guest.check("3cff7ec3b818061914a9dcee88f919a2af077e9777904687163e4fb2bc658364",
                     "f41cccf89c233b8c35bc2b75c8637e8a6ca976c040528c9f913746af77c3ff6c");

        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        // Use the real pack's item tags without unrelated recipe awards.
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        data->recipe_book.reset();
        ItemCommandSession test(version, true, true, false, true, data);
        test.record("clear");
        test.record("clear @s");
        test.record("clear @a");
        test.record("clear @a[name=Nobody]");
        test.record("clear bob");
        test.record("clear Nobody");
        test.record("clear bob test:missing");
        test.record("clear bob BAD");
        test.record("clear bob stone -1");
        test.record("clear bob stick 2147483648");
        test.record("clear bob stick +1");
        test.record("clear bob stick 1.5");
        test.record("clear bob stone 1x");
        test.record("clear bob stone 1 now");
        test.record("clear bob * 0");
        test.record("clear @a stone 0");
        test.record("clear @s stone 0");
        test.record("clear bob minecraft:air 0");
        test.check("87ea4fb51d821e32b46002ca5acf0610bcfbe6623c9fd09f20872df733c9ff7e",
                    "76483b57af6359568ba9165c008615e2ae7db5a3c624e0dfdff833c6776aff7e");
        test.record("item replace entity bob hotbar.0 with stick 2");
        test.record("item replace entity bob hotbar.7 with stick 3");
        test.record("item replace entity bob inventory.0 with stick 4");
        test.record("item replace entity bob inventory.26 with stick 5");
        test.record("item replace entity bob weapon.offhand with stick 6");
        test.record("item replace entity bob armor.head with stick 7");
        test.record("item replace entity carol hotbar.8 with stick 11");
        test.record("item replace entity alice hotbar.1 with stick 13");
        test.check("3ecbb6c42c51a5fdd9a9f1bbf6314bdb1adbfe909a1f6507d22b2fef39615a1f",
                    "4bab76cfee75e5ba39a5eabd832de5e29fb6f0738f5edac8c3ab2d9137aa0a12");
        test.record("clear BOB minecraft:stick 0");
        test.record("clear @a stick 0");
        test.record("clear @a[name=!bob] stick 0");
        test.record("clear bob #minecraft:planks 0");
        test.record("clear bob * 0");
        test.record("clear bob stick[count=2] 0");
        test.check("ff9ab2c4512f7b2371d72cd068c37944017014ebee07bc26999f66ac90b4259d",
                    "03b3407892e61dd98720149e7c89712b599c9659833976807f8b75910ed3b53a");
        require(test.stack(1, 36).count == 2 && test.stack(1, 5).count == 7, "counting preserves stacks");
        test.record("clear @a stick 2");
        test.record("clear @a stick 0");
        test.record("clear bob stick 4");
        test.record("clear bob stick 7");
        test.record("clear bob stick 4");
        test.record("clear bob stick 3");
        test.record("clear bob stick 2147483647");
        test.record("clear bob stick 2147483647");
        test.record("clear @a stick 0");
        test.record("clear @a stick 4");
        test.record("clear");
        test.record("clear @a stick");
        test.record("clear @a stick");
        test.check("47493593cc71a67211908df35513cd11daad6013b5ad23f9f6556b10152f946d",
                    "ecc8f12a93c10134a2b734f90db68189b34b3ecf2451dd65230da386aef2b3df");
        test.record("item replace entity carol armor.feet with iron_boots");
        test.record("item replace entity carol armor.legs with iron_leggings");
        test.record("item replace entity carol armor.chest with iron_chestplate");
        test.record("item replace entity carol armor.head with iron_helmet");
        test.record("item replace entity carol hotbar.8 with coal 17");
        test.record("item replace entity carol weapon.offhand with stone 3");
        test.record("item replace entity carol inventory.1 with dirt 8");
        test.record("clear @a * 0");
        test.record("clear carol * 2");
        test.record("clear carol");
        test.check("bfcb8c8ba64ac8a2a3ac3cd20325979e4f36327c8872a2229ebe83f35cd2b2e5",
                    "29cf3bf46c27bf03cf1ed5027de09c3861b7455ba0e154735d8d1bcf464c2bae");
        test.record("item replace entity @a hotbar.0 with coal 8");
        test.record("item replace entity @a inventory.0 with diamond 4");
        test.record("item replace entity @a weapon.offhand with coal 2");
        test.record("clear @a coal 0");
        test.record("clear @a[name=!alice] minecraft:coal");
        test.record("clear @s diamond");
        test.record("clear @a");
        test.record("clear");
        test.check("a772c36a9744234f9cc919417fac1fc1d867976c42417d4b676cca684a1a07a5",
                    "30ce306932a6cbfe43ad5d1de86029d33d964a94f3c109eea16d093e16adb964");
        test.record("help clear");
        test.record("help clear bob");
        test.check("3337391c4a629a0e0d60dc35a32d7ddcf8f1ec9f30e3df77667e761f8c9ea383",
                    "a087c46fce8c81f03bc543bfe70fd1e72f52c9df2f3018eb0dee3f5a19401b19");

        ItemCommandSession edge(version, true, true, false, true, data);
        edge.record("item replace entity bob armor.chest with iron_chestplate");
        edge.record("item replace entity bob armor.legs with iron_leggings");
        edge.record("item replace entity bob armor.head with iron_helmet");
        edge.record("item replace entity bob armor.feet with iron_boots");
        edge.record("item replace entity bob weapon.offhand with stick");
        edge.record("clear bob * 0");
        edge.record("clear bob * 1");
        edge.record("clear bob * 1");
        edge.record("clear bob * 1");
        edge.record("clear bob * 1");
        edge.record("clear bob * 1");
        edge.record("clear bob * 1");
        edge.check("cf38949ebb0da540c7d7ddb5a99fd9ed0d6cf2d5f3df78a63a17aad21c8db6cf",
                    "4a0dfff23fc0d4caa12aa741f00861ff410ef713744b4a164cd84b0361e52419");
        edge.record("item replace entity alice inventory.0 with oak_planks 7");
        edge.record("clear @s #planks 0");
        edge.record("clear alice #minecraft:planks 2");
        edge.record("clear @s #test:missing 0");
        edge.record("clear @s oak_planks[count=5] 0");
        edge.record("clear @s oak_planks[count=4] 0");
        edge.record("clear @s *[count=5] 0");
        edge.record("clear @s *[count=5] 3");
        edge.record("clear @s * 0");
        edge.record("clear @s oak_planks[minecraft:count=2] 0");
        edge.record("clear @s *[count=2] 2");
        edge.record("clear @s");
        edge.check("71055818d1f507fbd0a5959b575b1a993a87c9146ae04440fc5adae358572a64",
                    "8c6cbde6f77b1f133a60b4a3b446f985824e27d7488ae9b5488b2dc359efd7d0");
    }
}

CIRCUIT_TEST("clear preflights every slot and rejects unsafe predicates and stale player inventories") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession disabled(edition);
        disabled.h.command("clear @a");
        disabled.process();
        require(!disabled.h.queue.size() && disabled.collect() == ItemCommandSession::Results{}, "absent from old menus");
        ItemCommandSession test(edition, true, true, false, true);
        auto& h = test.h;
        test.run("@a hotbar.0 with stick 3");
        test.run("bob inventory.1 with coal 4");
        const auto reject = [&](std::string_view line) {
            const auto n = h.queue.next_admission();
            h.command(line);
            test.process();
            const auto result = test.collect();
            require(n == h.queue.next_admission() && !result[0].empty() &&
                    result[1].empty() && result[2].empty() && result[3].empty(), "no partial clear or menu refresh");
        };
        for (auto bad : {"clear ", "clear  bob", "clear @a stick[", "clear @a stick[count=]",
                         "clear @a stick[count=0]", "clear @a stick[count=100]",
                         "clear @a stick[count=2..]", "clear @a stick[custom_data={]", "clear @a #missing"})
            reject(bad);
        h.command("clear @a stick[custom_data={}]");
        test.process();
        const auto unmatched = test.collect();
        require(!h.queue.size() && unmatched[0].size() == 1 && unmatched[1].size() == 1 &&
                unmatched[2].size() == 1 && unmatched[3].size() == 1,
                "a valid empty compound matches no plain stack and refreshes each result");
        h.queue = CommandQueue{3, h.queue.next_admission()};
        reject("clear @a");
        h.queue.admit(SetPlayerSlot{test.key(1), 36, {items::stick, 2}}).value();
        reject("clear @a stick");
        reject("clear @a stick 0");
        test.advance();
        test.collect();
        h.command("clear @a stick 0");
        test.process();
        const auto count = test.collect();
        require(!h.queue.size() && count[0].size() == 1 && count[1].size() == 1 &&
                count[2].size() == 1 && count[3].size() == 1 &&
                test.stack(0, 36).count == 3 && test.stack(1, 36).count == 2, "read-only refresh");
        h.queue.admit(SetPlayerSlot{test.key(2), 3, {items::coal, 1}}).value();
        test.advance();
        test.collect();
        // Something in the crafting grid does not stop the command.
        h.command("clear @a stick");
        test.process();
        test.advance();
        test.collect();
        require(test.stack(0, 36).empty() && test.stack(1, 36).empty() && test.stack(2, 3).count == 1, "the grid is no obstacle");
    }
}

CIRCUIT_TEST("clear receipts follow published slots and cannot pass to another connection generation") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition, true, true, false, true);
        auto& h = test.h;
        test.run("@a hotbar.0 with stick 3");
        test.sessions.ticking({20, true}, view::Sessions::TickNotice::none, h.out);
        h.command("clear @a stick 1");
        h.command("item replace entity bob hotbar.1 with coal");
        test.process();
        test.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.queue.size() == 4 && test.collect() == ItemCommandSession::Results{}, "no receipts under freeze");
        test.sessions.ticking({20, false}, view::Sessions::TickNotice::none, h.out);
        test.advance();
        const auto result = test.collect();
        auto has = [](const Bytes& data, std::string_view needle) {
            return std::string_view(reinterpret_cast<const char*>(data.data()), data.size()).contains(needle);
        };
        require(result[0].size() == 2 && has(result[0][0], "commands.clear.") && has(result[0][1], "commands.item.") &&
                result[1].size() == 2 && result[2].size() == 3 && result[3].size() == 2, "admission order");
        test.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(test.collect() == ItemCommandSession::Results{}, "one result per target");
        h.command("clear @a");
        test.process();
        require(h.queue.size() == 4 && test.collect() == ItemCommandSession::Results{}, "await the verdict");
        h.network.leave(h.id);
        auto fresh = h.network.connect(h.bundle.protocol);
        h.network.admit({fresh, {"40f5db53-a47a-33ee-b1f6-db0e20deded4", "alice", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(fresh->id(), h.play("accept_teleportation").varint(1).take());
        require(h.id.slot == fresh->id().slot && h.id.generation != fresh->id().generation, "slot reused");
        test.advance();
        require(test.stack(1, 36).empty() && test.stack(1, 37).empty() && test.stack(2, 36).empty(), "accepted writes run");
        std::size_t cursor{};
        for (const auto& frame : h.selected(fresh->id(), cursor, {test.chat, test.slot})) {
            require(!has(frame, "commands.clear."), "no old confirmation for a new sender");
            if (protocol::open_packet(frame)->id == test.slot) {
                auto fields = protocol::open_packet(frame)->fields;
                const auto window = fields.varint().value();
                (void)fields.varint().value();
                require(window != 0 || fields.i16().value() != 0, "no old result refresh for a new target");
            }
        }
    }
}

CIRCUIT_TEST("give and item replace deliver component stacks to real player inventories before replying") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(edition, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        data->recipe_book.reset();
        ItemCommandSession test(edition, true, true, false, true, data, true);
        auto& h = test.h;
        const auto submit = [&](std::string_view text, std::size_t slots) {
            h.command(text);
            test.process();
            require(h.queue.size() == slots && test.collect() == ItemCommandSession::Results{}, "await slot verdicts");
            test.advance();
            const auto packets = test.collect();
            require(packets[0].size() == 1, "one reply to the source");
            const auto& reply = packets[0].front();
            const auto fragment = text.starts_with("give") ? "commands.give.success.single" : "commands.item.entity.set.success.";
            require(std::string_view(reinterpret_cast<const char*>(reply.data()), reply.size()).contains(fragment), text);
        };
        submit("give bob minecraft:arrow 65", 1);
        require(test.stack(1, 36) == ItemStack{items::arrow, 64} && test.stack(1, 37) == ItemStack{items::arrow, 1},
                "quantity split in pickup order");
        submit("give @a arrow 2", 3);
        require(test.stack(0, 36).count == 2 && test.stack(1, 37).count == 3 && test.stack(2, 36).count == 2,
                "all selected players receive the requested amount");
        submit("give Bob bow[enchantments={power:5},damage=120,unbreakable={}]", 1);
        const auto bow = test.stack(1, 38);
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto power = data->components.id_of("enchantment", "minecraft:power");
        require(power && bow.item == items::bow && bow.damage == 120 && bow.components.added().size() == 2 &&
                codec->enchantment_level(bow.components, *power) == 5, "registry lookup and durability");
        submit(R"(item replace entity bob weapon.offhand with tipped_arrow[potion_contents={potion:"minecraft:swiftness"},custom_data={key:"A B"}] 3)", 1);
        const auto arrow = test.stack(1, 45);
        require(arrow.item == items::tipped_arrow && arrow.count == 3 && arrow.components.added().size() == 2 &&
                codec->potion_of(arrow.components) == 13, "quoted whitespace within the component value");
        submit("item replace entity carol weapon.mainhand from entity bob weapon.offhand", 1);
        require(test.stack(2, 36) == arrow, "copy includes all components");
        submit("item replace entity carol hotbar.2 from entity bob hotbar.2", 1);
        require(test.stack(2, 38) == bow, "copy preserves damage and enchantment");
        submit("give @s minecraft:spectral_arrow[intangible_projectile={}]", 1);
        require(test.stack(0, 37).item == items::spectral_arrow && test.stack(0, 37).components.added().size() == 1,
                "special ammunition");
    }
}

CIRCUIT_TEST("equipment commands address body and saddle independently of the inventory menu") {
    ItemCommandSession test("java-1.21.8", true, true, false, true, {}, true, true, true, true, true);
    const auto inventory = [&] { return test.h.engine->player(test.key(1)).value(); };
    const auto submit = [&](std::string_view text) {
        test.h.command(text);
        test.advance();
        const auto result = test.collect();
        require(result[0].size() == 1, text);
        const auto& reply = result[0].front();
        return std::string(reinterpret_cast<const char*>(reply.data()), reply.size());
    };
    const auto body = "item replace entity bob armor.body with stone[equippable={slot:body}] 2";
    const auto saddle = "item replace entity bob saddle with stone[equippable={slot:saddle}] 2";
    require(submit(body).contains("success") && submit(saddle).contains("success"), "write both slots");
    const auto both = inventory();
    require(both.extra_equipment[0].count == 2 && both.extra_equipment[1].count == 2 &&
            std::ranges::all_of(both.slots, &ItemStack::empty), "two complete stacks outside personal slots");
    require(submit("item replace entity bob saddle with iron_ingot").contains("no_changed") &&
            inventory().extra_equipment == both.extra_equipment, "reject a mismatched item");
    const auto data = submit("data get entity bob equipment");
    require(data.contains("saddle") && data.contains("body") && data.find("saddle") < data.find("body"),
            "modern equipment compound has the saved order");
    require(submit("item replace entity carol weapon.offhand from entity bob armor.body").contains("success") &&
            test.stack(2, offhand_slot) == both.extra_equipment[0], "copy full component data");
    require(submit("item replace entity bob armor.head with stone").contains("success") &&
            submit("item replace entity bob weapon.offhand with stone").contains("success"), "prepare clear order");
    const auto count = [&](std::string_view slots) {
        return server::parse_item_slots(slots, true)->count(inventory(), 0, {});
    };
    require(count("armor.*") == 3 && count("saddle") == 2 && count("armor.body") == 2 &&
            count("weapon.*") == 1 && count("container.*") == 0, "only body belongs to the armor wildcard");
    require(submit("clear bob stone 3").contains("success"), "clear a prefix of the equipment");
    const auto left = inventory();
    require(left.slots[5].empty() && left.slots[offhand_slot].empty() &&
            left.extra_equipment[0].count == 1 && left.extra_equipment[1] == both.extra_equipment[1],
            "clear orders offhand before body and saddle");
    require(submit("clear bob").contains("success") && !inventory().has_extra_equipment(), "clear both");
    for (const auto* item : {"leather_horse_armor", "golden_horse_armor", "iron_horse_armor",
                             "diamond_horse_armor", "wolf_armor", "white_carpet"})
        require(submit(std::string("item replace entity bob armor.body with ") + item).contains("success"),
                "body accepts the default equippable component");
    require(submit("item replace entity bob saddle with saddle").contains("success"), "saddle default");
    require(!server::parse_item_slots("saddle", false) &&
            server::parse_item_slots("armor.body", false)->count(inventory(), 0, {}) == 0,
            "older commands cannot expose the two slots");
}

CIRCUIT_TEST("give and replacement commands preserve equipment slot, sound, swap flag and explicit removal") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition, true, true, false, true, {}, true, true, true, true, true);
        const auto submit = [&](std::string_view text) {
            test.h.command(text);
            test.process();
            require(test.h.queue.size() == 1 && test.collect() == ItemCommandSession::Results{}, text);
            test.advance();
            const auto replies = test.collect();
            require(replies[0].size() == 1, "private confirmation");
            const auto& reply = replies[0].front();
            const auto bytes = std::string_view(reinterpret_cast<const char*>(reply.data()), reply.size());
            require(bytes.contains("minecraft:equippable") && bytes.contains("success"), "reply includes the component");
        };
        submit(R"(give bob stone[equippable={slot:head,equip_sound:{sound_id:"x:wear",range:3f},swappable:false}] 3)");
        const auto stack = test.stack(1, 36);
        const auto gear = contracts::equippable(stack.components).value();
        require(stack.item == items::stone && stack.count == 3 && gear.slot == contracts::EquipSlot::head &&
                !gear.swappable && gear.equip_sound.name == "x:wear" && gear.equip_sound.range == 3, "custom stone");
        submit("item replace entity carol weapon.offhand from entity bob weapon.mainhand");
        require(test.stack(2, 45) == stack, "copy preserves all component bytes");
        submit("item replace entity bob weapon.mainhand with iron_helmet[!minecraft:equippable]");
        require(contracts::removes_equippable(test.stack(1, 36).components), "helmet removal");
        test.h.command("give bob stone[equippable={slot:invalid}]");
        test.process();
        require(!test.h.queue.size() && contracts::removes_equippable(test.stack(1, 36).components),
                "invalid components never reach simulation");
    }
}

CIRCUIT_TEST("giving and copying named splash potions preserve their translation key and scaled contents") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        const bool modern = std::string_view(edition) == "java-1.21.8";
        ItemCommandSession test(edition, true, true, false, true, {}, true, true, true, true, true);
        const auto submit = [&](std::string_view text) {
            test.h.command(text);
            test.process();
            require(test.h.queue.size() == 1 && test.collect() == ItemCommandSession::Results{}, text);
            test.advance();
            const auto replies = test.collect();
            require(replies[0].size() == 1, "one feedback packet");
            const auto& reply = replies[0].front();
            const auto bytes = std::string_view(reinterpret_cast<const char*>(reply.data()), reply.size());
            require(bytes.contains("item.minecraft.splash_potion.effect.test") && bytes.contains("custom_name") &&
                    bytes.contains("minecraft:potion_duration_scale") == modern, "translated name and hover components");
        };
        const std::string give = "give bob splash_potion[potion_contents={potion:swiftness,custom_name:test}";
        submit(give + (modern ? ",potion_duration_scale=0.5f]" : "]"));
        const auto stack = test.stack(1, 36);
        require(stack.item == items::splash_potion && stack.components.added().size() == (modern ? 2U : 1U), "named bottle");
        submit("item replace entity carol weapon.offhand from entity bob weapon.mainhand");
        require(test.stack(2, 45) == stack, "component values copied without loss");
    }
}

CIRCUIT_TEST("giving air acknowledges the requested amount without changing slots or admitting commands") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition, true, true, false, true, {}, true);
        for (const auto line : {"give bob air", "give bob minecraft:air 65", "give @a air 100",
                                "give bob air 101", "give bob air 6401", "give bob air 0", "give bob air 1 1", "give unknown air"}) {
            const auto first = test.h.queue.next_admission();
            test.h.command(line);
            test.process();
            const auto reply = test.collect();
            require(!test.h.queue.size() && first == test.h.queue.next_admission() &&
                    !reply[0].empty() && reply[1].empty() && reply[2].empty() && reply[3].empty(), line);
            const auto& packet = reply[0].front();
            const std::string_view bytes(reinterpret_cast<const char*>(packet.data()), packet.size());
            const auto text = std::string_view(line);
            const bool success = text == "give bob air" || text.ends_with("65") || text.ends_with("100");
            require(bytes.contains("commands.give.success.single") == success, line);
            if (success) {
                auto fields = protocol::open_packet(packet)->fields;
                const auto tag = protocol::nbt::read_network(fields).value();
                const auto* args = tag.find("with");
                require(args && args->items().size() == 3, line);
                const auto* count = args->items().front().find("");
                require(count && count->integer() == (text.ends_with("100") ? 100 : text.ends_with("65") ? 65 : 1), line);
                require(reply[0].size() == 1 && bytes.contains("block.minecraft.air") && !bytes.contains("show_item"), line);
            } else if (text.ends_with("101") || text.ends_with("6401")) {
                require(bytes.contains("commands.give.failed.toomanyitems"), line);
            }
        }
        test.advance();
        require(test.collect() == ItemCommandSession::Results{} && test.stack(1, 36).empty(), "no deferred change");
    }
}

CIRCUIT_TEST("give rejects overflow and stale or unauthorized targets before mutating any player") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession guest(edition, false);
        guest.h.command("give @s bow");
        guest.process();
        require(!guest.h.queue.size() && guest.collect()[0].size() == 2, "disabled command");
        ItemCommandSession hidden(edition);
        hidden.h.command("give @a bow");
        hidden.process();
        require(!hidden.h.queue.size() && hidden.collect() == ItemCommandSession::Results{}, "disabled menu");
        ItemCommandSession trusted(edition, true, true, true, true, {}, true);
        trusted.h.command("give @a arrow");
        trusted.process();
        require(!trusted.h.queue.size() && !trusted.collect()[0].empty(), "no mixed permission group");
        ItemCommandSession test(edition, true, true, false, true, {}, true);
        auto& h = test.h;
        const auto reject = [&](std::string_view text) {
            const auto first = h.queue.next_admission();
            h.command(text);
            test.process();
            const auto result = test.collect();
            require(h.queue.next_admission() == first && !result[0].empty() &&
                    result[1].empty() && result[2].empty() && result[3].empty(), text);
        };
        for (const auto line : {"give", "give @a", "give unknown bow", "give @a arrow 0", "give @a arrow 6401",
                                "give @a bow 101", "give @a bow 2147483647", "give @a bow 1 trailing", "give @a stone[missing=1]",
                                "give @a bow[enchantments={power:1}]", "give @a air[damage=1]",
                                "item replace entity bob hotbar.0 with bow[damage=1] 2",
                                "item replace entity bob hotbar.0 with bow[damage=1] 1 1"})
            reject(line);
        h.queue = CommandQueue{2, h.queue.next_admission()};
        reject("give @a stone");
        h.queue = CommandQueue{100, h.queue.next_admission()};
        h.queue.admit(SetPlayerSlot{test.key(2), 36, {items::stick, 2}}).value();
        reject("give @a stone");
        test.advance();
        test.collect();
        h.queue = CommandQueue{2, h.queue.next_admission()};
        reject("give @a bow 36");
        require(test.stack(0, 36).empty() && test.stack(1, 36).empty() && test.stack(2, 36).count == 2,
                "insufficient queue capacity preserves every inventory");
    }
}

CIRCUIT_TEST("give slots still commit when the sender disconnects but a later login receives no stale confirmation") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition, true, true, false, true, {}, true);
        auto& h = test.h;
        h.command("give bob bow");
        test.process();
        require(h.queue.size() == 1 && test.collect() == ItemCommandSession::Results{}, "unpublished update");
        h.network.leave(h.id);
        auto fresh = h.network.connect(h.bundle.protocol);
        h.network.admit({fresh, {"40f5db53-a47a-33ee-b1f6-db0e20deded4", "alice", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(fresh->id(), h.play("accept_teleportation").varint(1).take());
        require(fresh->id().slot == h.id.slot && fresh->id().generation != h.id.generation, "slot reused");
        test.advance();
        require(test.stack(1, 36) == ItemStack{items::bow, 1}, "target still received the bow");
        std::size_t read{};
        for (const auto& frame : h.selected(fresh->id(), read, {test.chat}))
            require(!std::string_view(reinterpret_cast<const char*>(frame.data()), frame.size()).contains("commands.give"),
                    "source generation changed");
    }
}

CIRCUIT_TEST("give publishes a bundle, pickup sound and slot per inserted portion before repeated metadata") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition, true, true, false, true, {}, true);
        auto& h = test.h;
        const auto open = h.packet("bundle_delimiter"), add = h.packet("add_entity");
        const auto data = h.packet("set_entity_data"), velocity = h.packet("set_entity_motion");
        const auto sound = h.packet("sound");
        std::vector<int> expected;
        for (int i = 0; i != 2; ++i) {
            expected.insert(expected.end(), {open, add, data});
            if (h.bundle.protocol == 769) expected.push_back(velocity);
            expected.insert(expected.end(), {open, sound, test.slot});
        }
        expected.insert(expected.end(), {data, data});
        h.command("give bob arrow 65");
        test.process();
        require(h.queue.size() == 1, "one admission for the recipient");
        test.advance();
        const auto frames = h.selected(test.peers[1], test.reads[1], {open, add, data, velocity, sound, test.slot});
        std::vector<int> got;
        std::vector<Bytes> metadata;
        for (const auto& packet : frames) {
            const auto id = protocol::open_packet(packet)->id;
            got.push_back(id);
            if (id == data) metadata.push_back(packet);
        }
        require(got == expected && metadata[0] == metadata[2] && metadata[1] == metadata[3], "ordered grant feedback");
        require(test.stack(1, 36) == ItemStack{items::arrow, 64} && test.stack(1, 37) == ItemStack{items::arrow, 1} &&
                h.engine->dump().overworld().entities.empty(), "ephemeral drops have expired");
        require(h.selected(test.peers[0], test.reads[0], {test.chat}).size() == 1, "one sender confirmation");
    }
}

CIRCUIT_TEST("give fills the last available stack and drops only the private remainder without a pickup sound") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(edition, true, true, false, true, {}, true);
        auto& h = test.h;
        const auto player = test.key(1);
        for (std::uint8_t slot = 9; slot < 45; ++slot)
            h.queue.admit(SetPlayerSlot{player, slot, slot == 36 ? ItemStack{items::arrow, 39} : ItemStack{items::stone, 64}}).value();
        test.advance();
        test.collect();
        h.command("give bob arrow 50");
        test.advance();
        const auto add = h.packet("add_entity"), data = h.packet("set_entity_data");
        const auto frames = h.selected(test.peers[1], test.reads[1], {add, data, h.packet("sound"), test.slot});
        std::vector<int> got;
        for (const auto& packet : frames) got.push_back(protocol::open_packet(packet)->id);
        require(got == std::vector<int>{add, data, data, test.slot}, "partial insert has no pickup sound");
        const auto world = h.engine->dump();
        const auto& drops = world.overworld().entities;
        require(test.stack(1, 36) == ItemStack{items::arrow, 64} && drops.size() == 1 && drops[0].item_owner() == player &&
                drops[0].item().stack == ItemStack{items::arrow, 25}, "room and ownership");
        require(h.selected(test.peers[0], test.reads[0], {test.chat}).size() == 1, "recipient success");
        h.command("give bob arrow 66");
        test.advance();
        const auto after = h.engine->dump();
        int remaining{};
        for (const auto& e : after.overworld().entities) {
            require(e.item_owner() == player && e.item().stack.item == items::arrow, "no public leftovers");
            remaining += e.item().stack.count;
        }
        require(remaining == 91, "full inventory retains every additional portion");
    }
}

CIRCUIT_TEST("block inventory conditions publish exact counts and respect hidden or unconfirmed commands") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version);
        auto& h = test.h;
        constexpr BlockPos pos{3,0,0};
        h.queue.admit(place(pos, blocks::barrel(Direction::north))).value();
        h.queue.admit(InsertItem{pos, 0, {items::apple, 4}}).value();
        test.advance();
        test.collect();
        const auto first = h.queue.next_admission();
        const auto read = [&](std::string_view text) {
            h.command(text);
            test.process();
            const auto result = test.collect();
            require(h.queue.next_admission() == first && result[0].size() == 1 &&
                    result[1].empty() && result[2].empty() && result[3].empty(), text);
            return result[0].front();
        };
        const auto pass = read("execute if items block ^3 ^ ^ container.* apple");
        require(pass == read("execute if items block 3 0 0 hotbar.0 apple[count=4]") &&
                pass != read("execute if items block 3 0 0 container.1 *") &&
                pass != read("execute unless items block 3 -1 0 container.1 *"),
                "a real match, an empty slot and a missing inventory differ");
        h.command("execute if items block 3 0 0 container.* apple run setblock 1 2 3 glass");
        test.process();
        require(h.queue.size() == 1, "the published stack authorizes the leaf");
        h.command("execute if items block 3 0 0 container.* apple run setblock 4 2 3 glass");
        test.process();
        require(h.queue.size() == 1, "no stale read during a pending write");
        ItemCommandSession guest(version, false), hidden(version, true, false);
        for (auto* closed : {&guest, &hidden}) {
            closed->h.queue.admit(place(pos, blocks::barrel(Direction::north))).value();
            closed->advance();
            closed->h.command("execute unless items block 3 0 0 container.* * run setblock 1 2 3 stone");
            closed->process();
            require(!closed->h.queue.size(), "no block inspection without the existing item channel");
        }
    }
}

CIRCUIT_TEST("copying a block slot extends only enabled v15 item command trees") {
    constexpr std::string_view hashes[2][2] = {
        {"bf459a5af42fe7009a1057cec781292745533993de26a59f70ad4050e9bf8002",
         "1f0e3691cdd18427c2398b1fafa5b33afde176290710ce3d98685a36f76b88c5"},
        {"cab5b64053ece93fb25fcc7f09ca4395cae3079062bf99c8135cbc55cbe12c77",
         "8c3f44ab3490e823a622e2f831a37a3a3915c46d45c16c873866b25ae2bb093a"}
    };
    constexpr view::ExtraCommands current{.effects = true, .spawnpoint = true, .recipes = true, .spectate = true,
        .attributes = true, .items = true, .clear = true, .default_mode = true, .give = true, .block_source = true};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, player_rules);
        require(!view::operator_menu(bundle, 2, false, true, current).help, "no directory for a disabled menu");
        for (auto hidden : {view::operator_menu(legacy, 2, true, true, current),
                            view::operator_menu(bundle, 2, true, true, {.items = true}),
                            view::operator_menu(bundle, 2, true, true, {.block_source = true})})
            require(hidden.help && !block_source_commands(*hidden.help), "a block source requires an enabled item command");
        for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
            const auto menu = view::operator_menu(bundle, level, true, true, current);
            require(menu.help && block_source_commands(*menu.help) && item_commands(*menu.help) &&
                    storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][level.has_value()],
                    "the observed argument order includes block and entity sources");
        }
    }
}

CIRCUIT_TEST("item replacement copies one committed container slot to a whole audience without moving its contents") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true);
        auto& h = test.h;
        constexpr BlockPos pos{3,0,0};
        h.queue.admit(place(pos, blocks::barrel(Direction::north))).value();
        h.queue.admit(InsertItem{pos, 0, {items::apple, 4}}).value();
        h.queue.admit(InsertItem{pos, 26, {items::apple, 7}}).value();
        test.advance();
        test.collect();
        const auto copy = [&](std::string_view text, std::size_t players, bool change) {
            h.command(text);
            test.process();
            require(h.queue.size() == players && test.collect() == ItemCommandSession::Results{}, text);
            test.advance();
            const auto packets = test.collect();
            require(packets[0].size() == 1, text);
            const auto& bytes = packets[0].front();
            const auto key = players == 1 ? "commands.item.entity.set.success.single" :
                                           "commands.item.entity.set.success.multiple";
            require(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()).contains(key), text);
            for (std::size_t i = 1; i <= 3; ++i)
                require(packets[i].size() == (change && i <= players ? 1u : 0u), text);
        };
        copy("item replace entity @a hotbar.1 from block ^3 ^ ^ container.0", 3, true);
        copy("item replace entity @a hotbar.1 from block ~3 ~ ~ hotbar.0", 3, false);
        for (int i = 0; i < 3; ++i) require(test.stack(i, 37) == ItemStack{items::apple, 4}, "the same source stack");
        copy("item replace entity @s hotbar.1 from block 3 0 0 container.26", 1, true);
        require(test.stack(0, 37) == ItemStack{items::apple, 7}, "last valid barrel slot");
        copy("item replace entity @a hotbar.1 from block 3 0 0 container.1", 3, true);
        for (int i = 0; i < 3; ++i) require(test.stack(i, 37).empty(), "an empty slot clears the destination");
        const auto slots = h.engine->block_entity(DimensionId::overworld, pos).value().value().slots;
        require(slots.at(0) == ItemStack{items::apple, 4} && slots.at(26) == ItemStack{items::apple, 7},
                "no extraction or reordering");
        copy("item replace entity @s hotbar.2 with bow[damage=7,custom_data={stamp:9}]", 1, true);
        const auto bow = test.stack(0, 38);
        require(bow.item == items::bow && bow.damage == 7 && !bow.components.empty(), "component-bearing input");
        h.queue.admit(InsertItem{pos, 4, bow}).value();
        test.advance();
        test.collect();
        copy("item replace entity @a hotbar.1 from block 3 0 0 container.4", 3, true);
        for (int i = 0; i < 3; ++i) require(test.stack(i, 37) == bow, "damage and components survive the copy");
    }
}

CIRCUIT_TEST("invalid or unconfirmed block sources never partly replace player slots") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto setup = [](ItemCommandSession& test) {
            constexpr BlockPos pos{3,0,0};
            test.h.queue.admit(place(pos, blocks::barrel(Direction::north))).value();
            test.h.queue.admit(InsertItem{pos, 0, {items::apple, 4}}).value();
            test.advance();
            test.collect();
        };
        constexpr auto copy = "item replace entity @a hotbar.1 from block 3 0 0 container.0";
        ItemCommandSession test(version, true, true, false, false, {}, true, true);
        setup(test);
        const auto deny = [](ItemCommandSession& test, std::string_view text) {
            const auto before = test.h.queue.next_admission();
            test.h.command(text);
            test.process();
            const auto packets = test.collect();
            require(before == test.h.queue.next_admission() && packets[1].empty() && packets[2].empty() &&
                    packets[3].empty(), text);
            for (int i = 0; i < 3; ++i) require(test.stack(i, 37).empty(), "no partial target change");
        };
        for (auto args : {"3 0 0 container.33", "3 0 0 container.*", "3 -1 0 container.0", "900000 0 0 container.0",
                          "^3 0 ^ container.0", "3 0 0 container.0 modifier", "3 0", "3 0 0"})
            deny(test, std::string("item replace entity @a hotbar.1 from block ") + args);
        test.h.queue.admit(place({3,0,0}, blocks::air())).value();
        deny(test, copy);
        ItemCommandSession guest(version, false), hidden(version, true, true, false, false, {}, true),
                           mixed(version, true, true, true, false, {}, true, true);
        for (auto* closed : {&guest, &hidden, &mixed}) {
            setup(*closed);
            deny(*closed, copy);
        }
    }
}

CIRCUIT_TEST("block destinations retain both item command graphs and their individual help branches") {
    constexpr std::string_view hashes[2][2] = {
        {"51c6a53fedc3f5e6dbd7bc52c4714e3258324143cbced36b7c5cf9a79a2d088e",
         "8f0fca5ba374b644bee163503b6f63325ea123041cf03dcc49f14b6771a7cfee"},
        {"7822440610a9e09c9267bc51ebe0ac818ea9d8f1548b2aa6a7dab02884e1e7be",
         "3cbf6d1103afb951f774651f394c84c9fa7cb7f9e941c78828cb1ee4301a621d"}
    };
    constexpr view::ExtraCommands current{.effects = true, .spawnpoint = true, .recipes = true, .spectate = true,
        .attributes = true, .items = true, .clear = true, .default_mode = true, .give = true,
        .block_source = true, .block_target = true};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, player_rules);
        require(!view::operator_menu(bundle, 2, false, true, current).help, "no directory for a disabled menu");
        // Help follows the longest recognized path, including when its
        // last word is unknown. Compare the actual destination branches.
        const std::string entity = "/item replace entity <targets> <slot> (with|from)";
        const std::string block = "/item replace block <pos> <slot> (with|from)";
        for (auto hidden : {view::operator_menu(legacy, 2, true, true, current),
                            view::operator_menu(bundle, 2, true, true, {.items = true, .block_source = true}),
                            view::operator_menu(bundle, 2, true, true, {.items = true, .block_target = true})})
            require(hidden.help && !block_target_commands(*hidden.help) &&
                    command_usage(*hidden.help, "item replace") == std::vector{entity},
                    "no block destination without full access");
        for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
            const auto menu = view::operator_menu(bundle, level, true, true, current);
            require(menu.help && block_target_commands(*menu.help) &&
                    command_usage(*menu.help, "item replace") == std::vector{block, entity} &&
                    command_usage(*menu.help, "item replace block") == std::vector{block} &&
                    storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][level.has_value()],
                    "exact operator projection and help");
        }
    }
}

bool contains_key(const Bytes& message, std::string_view key) {
    return std::string_view(reinterpret_cast<const char*>(message.data()), message.size()).contains(key);
}

CIRCUIT_TEST("block writes replace stacks on the chosen half and acknowledge even an identical assignment") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true);
        auto& h = test.h;
        constexpr BlockPos left{3,0,0}, right{4,0,0}, barrel{2,0,0};
        h.queue.admit(place(left, blocks::chest(Direction::north, blocks::ChestType::left))).value();
        h.queue.admit(place(right, blocks::chest(Direction::north, blocks::ChestType::right))).value();
        h.queue.admit(place(barrel, blocks::barrel(Direction::north))).value();
        test.advance();
        test.collect();
        const auto stack = [&](BlockPos p, int slot) {
            return h.engine->block_entity(DimensionId::overworld, p).value().value().slots.at(slot);
        };
        const auto submit = [&](std::string_view command) {
            h.command(std::string("item replace block ") + std::string(command));
            test.process();
            require(h.queue.size() == 1 && test.collect() == ItemCommandSession::Results{}, command);
            test.advance();
            const auto result = test.collect();
            require(result[0].size() == 1 && contains_key(result[0][0], "commands.item.block.set.success") &&
                    result[1].empty() && result[2].empty() && result[3].empty(), command);
            return result[0].front();
        };
        const auto first = submit("3 0 0 container.0 with apple 4");
        require(first == submit("3 0 0 container.0 with apple 4"), "a repeated assignment succeeds");
        submit("3 0 0 container.26 with apple 6");
        submit("4 0 0 container.0 with apple 7");
        submit("^2 ^ ^ container.1 from block 3 0 0 container.26");
        submit("2 0 0 container.1 from block 2 0 0 container.1");
        test.run("bob hotbar.2 with arrow 8");
        submit("~2 ~ ~ hotbar.3 from entity Bob hotbar.2");
        submit("2 0 0 container.7 with bow[damage=7,custom_data={stamp:9}]");
        submit("4 0 0 container.3 from block 2 0 0 container.7");
        const auto bow = stack(barrel, 7);
        require(stack(left, 0) == ItemStack{items::apple, 4} && stack(right, 0) == ItemStack{items::apple, 7} &&
                stack(barrel, 1) == ItemStack{items::apple, 6} && stack(barrel, 3) == ItemStack{items::arrow, 8} &&
                test.stack(1, 38) == stack(barrel, 3) && bow.item == items::bow && bow.damage == 7 &&
                !bow.components.empty() && stack(right, 3) == bow, "block and player copies preserve their sources");
        const auto clear = submit("3 0 0 container.26 with air");
        require(clear == submit("3 0 0 container.0 from block 2 0 0 container.24"), "copying an empty stack clears");
        submit("3 0 0 inventory.0 with apple 2");
        require(stack(left, 26).empty() && stack(left, 0).empty() && stack(left, 9) == ItemStack{items::apple, 2} &&
                stack(right, 0).count == 7 && stack(right, 3) == bow, "edits stay on the addressed half");
    }
}

CIRCUIT_TEST("a hopper, a dispenser and a shulker box take a stack by command") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true);
        auto& h = test.h;
        int x = 2;
        for (const auto block : {blocks::hopper(), blocks::dispenser(Direction::up), blocks::shulker_box(Direction::up)}) {
            const BlockPos pos{x++, 0, 0};
            h.queue.admit(place(pos, block)).value();
            test.advance();
            test.collect();
            h.command(std::format("item replace block {} 0 0 container.1 with apple 5", pos.x));
            test.process();
            test.advance();
            const auto cell = h.engine->block_entity(DimensionId::overworld, pos).value().value();
            require(contains_key(test.collect()[0].front(), "commands.item.block.set.success") &&
                    cell.slots[1] == ItemStack{items::apple, 5}, std::format("{} slots", cell.slots.size()));
        }
    }
}

CIRCUIT_TEST("refused container assignments do not discard items or consume admissions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true);
        auto& h = test.h;
        constexpr BlockPos pos{3,0,0};
        h.queue.admit(place(pos, blocks::chest())).value();
        h.queue.admit(place({4,0,0}, blocks::crafter(Direction::north))).value();
        h.queue.admit(InsertItem{pos, 2, {items::arrow, 2}}).value();
        test.advance();
        test.collect();
        const auto deny = [&](std::string_view command, std::string_view key) {
            const auto before = h.queue.next_admission();
            h.command(std::string("item replace block ") + std::string(command));
            test.process();
            const auto result = test.collect();
            require(before == h.queue.next_admission() && !result[0].empty() && contains_key(result[0].front(), key) &&
                    result[1].empty() && result[2].empty() && result[3].empty(), command);
        };
        deny("3 0 0 container.2 with air 3", "arguments.item.overstacked");
        deny("3 0 0 container.2 with bow 2", "arguments.item.overstacked");
        deny("^3 ~ ^ container.2 with apple 3", "argument.pos.mixed");
        deny("3 0 0 container.27 with apple", "commands.item.target.no_such_slot");
        deny("3 0 0 container.2 with missing", "argument.item.id.invalid");
        deny("3 -1 0 container.2 with apple", "commands.item.target.not_a_container");
        deny("3 0 0 container.2 from block 3 -1 0 container.1", "commands.item.source.not_a_container");
        deny("3 0 0 container.2 from block 3 0 0 container.28", "commands.item.source.no_such_slot");
        deny("3 0 0 container.2 from entity missing hotbar.1", "argument.entity.notfound.entity");
        deny("900000 0 0 container.2 with apple", "argument.pos.unloaded");
        deny("4 0 0 container.2 with apple", "unavailable");
        deny("3 0 0 container.2 from entity @a hotbar.0", "argument.entity.toomany");
        h.queue.admit(place({7,0,0}, blocks::stone())).value();
        deny("3 0 0 container.2 with apple", "unavailable");
        require(h.engine->block_entity(DimensionId::overworld, pos).value().value().slots[2] == ItemStack{items::arrow, 2},
                "the previous stack is intact");
        ItemCommandSession guest(version, false), hidden(version, true, true, false, false, {}, true, true);
        for (auto* closed : {&guest, &hidden}) {
            closed->h.queue.admit(place(pos, blocks::chest())).value();
            closed->advance();
            closed->collect();
            closed->h.command("item replace block 3 0 0 container.2 with apple");
            closed->process();
            require(!closed->h.queue.size() && !closed->collect()[0].empty(), "a disabled assignment cannot run");
        }
    }
}
CIRCUIT_TEST("give conserves each recipient's bows when a group exceeds all inventories or only the last") {
    for (auto edition : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool occupied : {false, true}) {
            ItemCommandSession test(edition, true, true, false, true, {}, true);
            auto& h = test.h;
            const std::array owners{test.key(0), test.key(1), test.key(2)};
            const auto sticks = ItemStack{items::stick, 2};
            if (occupied) {
                h.queue = CommandQueue{100, h.queue.next_admission()};
                h.queue.admit(SetPlayerSlot{owners.back(), 36, sticks}).value();
                test.advance();
                test.collect();
            }
            // These commands formerly exceeded the inventory-only path.
            // Each recipient now owns a separate grant and any real drops.
            const int amount = occupied ? 36 : 37;
            const auto first = h.queue.next_admission();
            h.command(occupied ? "give @a bow 36" : "give @a bow 37");
            test.process();
            require(h.queue.size() == owners.size() && test.collect() == ItemCommandSession::Results{},
                    "one pending command per player, no early success");
            require(h.queue.all_pending([&](auto admission, const CommandBody& body, DimensionId dimension) {
                const auto* grant = contracts::get_if<PlayerGive>(&body);
                return grant && dimension == level && grant->player == owners.at(admission - first) &&
                       grant->unit == ItemStack{items::bow, 1} && grant->count == amount;
            }), "the original amounts are admitted in join order");
            test.advance();
            const auto result = test.collect();
            require(result[0].size() == 1 && contains_key(result[0][0], "commands.give.success.single"),
                    "exactly one group confirmation");
            const auto world = h.engine->dump();
            const auto& drops = world.overworld().entities;
            require(drops.size() == (occupied ? 1 : 3), "no transient images in the remaining world");
            std::array<int, 3> outside{};
            for (const auto& drop : drops) {
                const auto owner = drop.item_owner();
                require(owner && drop.item().stack == ItemStack{items::bow, 1} && drop.item().age == 1,
                        "a fresh private bow");
                const auto match = std::ranges::find(owners, *owner);
                require(match != owners.end(), "drop belongs to a selected player");
                ++outside.at(match - owners.begin());
            }
            for (std::size_t i = 0; i < owners.size(); ++i) {
                const auto inventory = h.engine->player(owners[i]).value();
                int inside{};
                for (std::size_t slot = 0; slot < inventory.slots.size(); ++slot) {
                    const auto& stack = inventory.slots[slot];
                    if (occupied && i == 2 && slot == 36) require(stack == sticks, "original stack preserved");
                    else if (slot >= 9 && slot < 45) {
                        require(stack == ItemStack{items::bow, 1}, "one bow per free inventory slot");
                        ++inside;
                    } else require(stack.empty(), "no equipment or crafting spill");
                }
                require(inside + outside[i] == amount && outside[i] == (!occupied || i == 2),
                        "private and stored quantities conserve each command amount");
            }
        }
    }
}

CIRCUIT_TEST("container data declarations match the two permission-filtered block query graphs") {
    constexpr std::string_view hashes[2][2] = {
        {"1beb5a62c611d0039737ad4223e1eac43905feabff982d32d7443f1033e43814",
         "116c137dfbaa4f5d4928ff165f74de249eed6c6d6dff5971a862e33932a06633"},
        {"b5cdac45a75882e5ed934724832d053bcd7a5a304f6ce16281abd6750980d56e",
         "89ae94769d25fb4212052b3e0909ddfc6f13094db81ce5a614f3382c121271fd"}
    };
    constexpr view::ExtraCommands current{.effects = true, .spawnpoint = true, .recipes = true, .spectate = true,
        .attributes = true, .items = true, .clear = true, .default_mode = true, .give = true,
        .block_source = true, .block_target = true, .data = true};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, player_rules);
        require(!view::operator_menu(bundle, 2, false, true, current).help, "no guest command directory");
        for (auto hidden : {view::operator_menu(legacy, 2, true, true, current),
                            view::operator_menu(bundle, 2, true, true, {.items = true})})
            require(!data_commands(*hidden.help) && !command_usage(*hidden.help, "data"), "hidden data root");
        for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
            const auto menu = view::operator_menu(bundle, level, true, true, current);
            require(menu.help && data_commands(*menu.help) && command_usage(*menu.help, "data get block") &&
                    storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][level.has_value()],
                    "target position, NBT path and scale with the release-specific shared argument");
        }
    }
}

CIRCUIT_TEST("container queries preserve compact lists, sparse physical slots and block reply bytes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true, true);
        auto& h = test.h;
        constexpr BlockPos left{11,-60,6}, right{12,-60,6}, barrel{10,-60,6};
        h.queue.admit(place(left, blocks::chest(Direction::north, blocks::ChestType::left))).value();
        h.queue.admit(place(right, blocks::chest(Direction::north, blocks::ChestType::right))).value();
        h.queue.admit(place(barrel, blocks::barrel(Direction::north))).value();
        test.advance();
        test.collect();
        Bytes success, errors;
        const auto read = [&](std::string_view args, std::string_view error = {}) {
            const auto next = h.queue.next_admission();
            h.command("data get block " + std::string(args));
            test.process();
            for (int i : {1, 2}) {
                auto at = test.reads[i];
                require(h.selected(test.peers[i], at, {test.chat}).empty(), "read is private to sender");
            }
            const auto result = test.collect();
            require(h.queue.next_admission() == next && result[0].size() == 1 && result[1].empty() &&
                    result[2].empty() && result[3].empty(), args);
            const auto& packet = result[0].front();
            require(contains_key(packet, error.empty() ? "commands.data.block." : error), args);
            auto& bytes = error.empty() ? success : errors;
            bytes.insert(bytes.end(), packet.begin(), packet.end());
        };
        read("11 -60 6 Items");
        read("11 -60 6 Items[0]", "arguments.nbtpath.nothing_found");
        read("10 -61 6 Items", "commands.data.block.invalid");
        for (auto stack : {"11 -60 6 container.26 with apple 7", "11 -60 6 container.2 with arrow",
                           "12 -60 6 container.0 with stick", "10 -60 6 container.3 with bow[damage=7,custom_data={stamp:9}]"}) {
            h.command("item replace block " + std::string(stack));
            test.advance();
            const auto packets = test.collect();
            require(packets[0].size() == 1 && contains_key(packets[0][0], "commands.item.block.set.success"), stack);
        }
        for (auto path : {"Items", "Items[1]", "Items[0]", "Items[-1]", "Items[1].Slot", "Items[1].id",
                          "Items[1].count", "Items[0].count"})
            read("11 -60 6 " + std::string(path));
        read("11 -60 6 Items[0].components", "arguments.nbtpath.nothing_found");
        read("11 -60 6 Items[1].count -2.5");
        read("11 -60 6 Items[26]", "arguments.nbtpath.nothing_found");
        read("11 -60 6 Items[].count", "commands.data.get.multiple");
        read("11 -60 6 Items[{Slot:26b}].count");
        read("12 -60 6 Items");
        read("~10 ~-60 ~6 Items");
        read(R"(^10 ^-60 ^6 Items[0].components."minecraft:damage")");
        read("11 -60 6");
        read("11 -60 6 Missing", "arguments.nbtpath.nothing_found");
        read("150000 -60 6 Items", "argument.pos.unloaded");
        const bool modern = h.bundle.protocol == 772;
        require(storage::sha256_hex(success) == (modern ?
                "d48aa50f5268addb78fabceadcea5fae957a00feed044e09dcadee35e012fad6" :
                "0842a7bac5769d7ec1a7a4e2ba1a01f9d4554133189a9303bba0baf470baa4e5"), "fifteen data replies");
        require(storage::sha256_hex(errors) == (modern ?
                "d3b1b5b65cf710325d8324aa8f30c83efac91ab398fdb40a7606c4603cf8b114" :
                "a02bde89a24328858c5236a8280113f0a7cb7d39316cc4b7792893ced431c873"), "seven invalid data reads");
    }
}

CIRCUIT_TEST("data reads reject pending writes, unsupported syntax and unauthorized senders") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        constexpr auto request = "data get block 11 -60 6 Items";
        ItemCommandSession guest(version, false);
        guest.h.command(request);
        guest.process();
        auto error = guest.collect()[0];
        require(!guest.h.queue.size() && error.size() == 2 && contains_key(error[0], "command.unknown.command") &&
                contains_key(error[1], request), "unknown command with context");
        auto denied = error[0];
        denied.insert(denied.end(), error[1].begin(), error[1].end());
        require(storage::sha256_hex(denied) == (guest.h.bundle.protocol == 772 ?
                "8bbde88334fc573cd8e822321c3d0e25fbc4ed128b4d9abddfb0a90b8f03902c" :
                "4e48ff5660ac198e5c86dcd1ecdb377cfb16e4487b53089e8e3ae9f41bfae6ca"), "guest denial and context bytes");
        ItemCommandSession hidden(version);
        hidden.h.command(request);
        hidden.process();
        require(!hidden.h.queue.size() && hidden.collect() == ItemCommandSession::Results{}, "previous menu");
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true, true);
        auto& h = test.h;
        h.queue.admit(place({11,-60,6}, blocks::chest())).value();
        test.advance();
        test.collect();
        const auto reject = [&](std::string_view text, std::string_view reply = "Unsupported block data query.") {
            const auto next = h.queue.next_admission();
            h.command(text);
            test.process();
            const auto result = test.collect();
            require(h.queue.next_admission() == next && result[0].size() == 1 && contains_key(result[0][0], reply), text);
        };
        for (auto suffix : {"Items[", "Items[0].", "Items[999999999999]", "Items[{Slot:2}]", "Items[0][0]",
                            "Items 2", "x NaN", "x -inf", "x 1000000000", "x 1 trailing"})
            reject(std::string("data get block 11 -60 6 ") + suffix);
        // Only command blocks and comparators can change. The edit fails here.
        reject("data merge block 11 -60 6 {}", "Test failed");
        reject("data get entity bob");
        h.command("item replace block 11 -60 6 container.1 with stick");
        test.process();
        require(h.queue.size() == 1, "pending write");
        reject(request, "Block changes may be pending. Retry after a complete tick.");
        test.advance();
        test.collect();
        h.command(request);
        test.process();
        const auto read = test.collect();
        require(!h.queue.size() && read[0].size() == 1 && contains_key(read[0][0], "minecraft:stick"),
                "new content visible only after commit");
    }
}


CIRCUIT_TEST("component filters reproduce exact clear, player and container responses across both item schemas") {
    struct Pack {
        std::filesystem::path root;
        Pack() {
            auto path = (std::filesystem::temp_directory_path() / "circuit-filter-XXXXXX").string();
            require(::mkdtemp(path.data()) != nullptr, "temporary item tag");
            root = path;
            std::filesystem::create_directories(root / "data/audit/tags/item");
            std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})";
            std::ofstream(root / "data/audit/tags/item/tools.json") << R"({"values":["minecraft:stick","minecraft:bow"]})";
        }
        ~Pack() {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    } pack;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool modern = bundle.protocol == 772;
        const auto jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {pack.root}}).value());
        data->recipe_book.reset();
        ItemCommandSession test(version, true, true, false, true, data, true);
        for (std::string_view setup : {
            "item replace entity bob hotbar.0 with stick 4",
            R"(item replace entity bob hotbar.1 with stick[custom_data={stamp:9,group:{id:"A"}}] 3)",
            "item replace entity bob hotbar.2 with stick[minecraft:custom_data={stamp:9}] 5",
            "item replace entity bob hotbar.3 with stick[custom_data={stamp:9b}] 7",
            "item replace entity bob hotbar.4 with bow",
            "item replace entity bob hotbar.5 with bow[damage=7,custom_data={stamp:9}]",
            "item replace entity bob hotbar.6 with tipped_arrow[potion_contents=swiftness] 6",
            "item replace entity bob hotbar.7 with arrow[intangible_projectile={}] 8",
            modern ? "item replace entity bob hotbar.8 with bow[enchantments={power:2}]"
                   : "item replace entity bob hotbar.8 with bow[enchantments={levels:{power:2}}]"
        }) test.run(setup.substr(std::string_view("item replace entity ").size()));
        auto& h = test.h;
        h.queue.admit(place({11,-60,6}, blocks::chest())).value();
        auto tagged = test.stack(1, 38);
        require(tagged.count == 5 && !tagged.components.empty(), "a stamped stack in Bob's hotbar");
        tagged.count = 4;
        h.queue.admit(InsertItem{{11,-60,6}, 3, tagged}).value();
        test.advance();
        test.collect();

        // Hash the complete system chat packet bodies in the server's order,
        // including zero-match failures. Queries never consume admissions.
        Bytes messages;
        auto ask = [&](std::string_view text) {
            const auto first = h.queue.next_admission();
            h.command(text);
            test.process();
            const auto packets = test.collect();
            require(first == h.queue.next_admission() && packets[0].size() == 1 &&
                    packets[1].empty() && packets[2].size() == std::size_t(text.starts_with("clear ")) && packets[3].empty(), text);
            messages.insert(messages.end(), packets[0][0].begin(), packets[0][0].end());
        };
        for (auto text : {
            "clear bob *[count=5] 0",
            "clear bob stick[custom_data={stamp:9}] 0",
            R"(clear bob stick[custom_data={group:{id:"A"},stamp:9}] 0)",
            "clear bob stick[custom_data={stamp:9b}] 0",
            "clear bob stick[custom_data={stamp:9L}] 0",
            "clear bob stick[custom_data={}] 0",
            R"(clear bob stick[minecraft:custom_data={stamp: 9, group: {id: "A"}}] 0)",
            "clear bob stick[custom_data] 0",
            "clear bob stick[!custom_data] 0",
            "clear bob stick[!custom_data={stamp:9}] 0",
            "clear bob stick[custom_data~{stamp:9}] 0",
            "clear bob *[custom_data={stamp:9}] 0",
            "clear bob #audit:tools[custom_data={stamp:9}] 0",
            "clear bob stick[count=5,custom_data={stamp:9}] 0",
            "clear bob stick[custom_data={stamp:9},count=3] 0",
            "clear bob stick[damage=0] 0",
            "clear bob stick[!damage] 0",
            "clear bob bow[damage=0] 0",
            "clear bob bow[damage=7] 0",
            "clear bob *[damage] 0",
            "clear bob *[!damage] 0",
            "clear bob bow[damage=7,damage=7] 0",
            "clear bob bow[custom_data={stamp:9},damage=7] 0",
            "clear bob bow[unbreakable] 0",
            "clear bob *[potion_contents] 0",
            "clear bob tipped_arrow[potion_contents=swiftness] 0",
            R"(clear bob *[potion_contents={potion:"minecraft:swiftness"}] 0)",
            "clear bob arrow[intangible_projectile={}] 0",
            modern ? "clear bob bow[enchantments={power:2}] 0"
                   : "clear bob bow[enchantments={levels:{power:2}}] 0",
            "clear bob *[enchantments] 0"
        }) ask(text);
        require(storage::sha256_hex(messages) == (modern ? "a037ae88cc03819b37927dc58ecbb34c870e315c04af48e091c9c490cff90ab5"
                                         : "2e16c35614dc6549170c53ca7a91e8c585a508b30313ac23f2f666ef8fe44797"), "all thirty player filters");
        messages.clear();
        for (auto text : {
            "execute if items entity bob hotbar.* stick[custom_data={stamp:9}]",
            "execute if items entity bob hotbar.* *[custom_data~{stamp:9}]",
            "execute if items entity bob hotbar.* #audit:tools[custom_data={stamp:9}]",
            "execute unless items entity bob hotbar.* stick[custom_data={}]",
            "execute if items entity bob hotbar.* bow[damage=0]",
            modern ? "execute if items entity bob hotbar.* bow[enchantments={power:2}]"
                   : "execute if items entity bob hotbar.* bow[enchantments={levels:{power:2}}]",
            "execute if items block 11 -60 6 container.* stick[custom_data={stamp:9}]",
            "execute unless items block 11 -60 6 container.* stick[custom_data={stamp:9}]"
        }) ask(text);
        require(storage::sha256_hex(messages) == (modern ? "cefee7de1529b9b4259378dfdb87d17d58d7d7f1efd853148e59c18d32d0ec38"
                                         : "d8976870072c21c3890935b31e744ac8e8a933d413309c2308d498fdd455a599"), "both execute senses and both inventory sources");
        messages.clear();
        for (auto text : {
            "clear bob stick[custom_data={stamp:9}] 2",
            "clear bob stick[custom_data={stamp:9}] 0",
            "clear bob stick[custom_data={stamp:9}] 100",
            "clear bob stick[custom_data={stamp:9}] 0"
        }) {
            h.command(text);
            test.process();
            const bool write = h.queue.size() != 0;
            if (write) {
                require(h.queue.size() == 1 && test.collect() == ItemCommandSession::Results{}, "wait for the changed slot");
                test.advance();
            }
            const auto packets = test.collect();
            require(packets[0].size() == 1 && packets[1].empty() && packets[2].size() == 1 + std::size_t(write) &&
                    packets[3].empty(), text);
            messages.insert(messages.end(), packets[0][0].begin(), packets[0][0].end());
        }
        require(storage::sha256_hex(messages) == (modern ? "f4a9d2fd38b2d03b6ebb62a9632ad1e937a19278d1edc261d812370e536828d0"
                                         : "b37d1be2fb5cf68e7dd461eb54688e73b52197b7df454aa63f1a599b05d6372b"), "limited removal followed by remaining quantity");
        require(test.stack(1, 36).count == 4 && test.stack(1, 37).count == 3 && test.stack(1, 38).empty() &&
                test.stack(1, 39).count == 7, "plain, superset and byte-valued stacks were untouched");
    }
}

CIRCUIT_TEST("item conditions reject malformed and stale filters before any player or block mutation") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession guest(version, false);
        Bytes messages;
        for (auto text : {
            "clear bob stick[custom_data={stamp:9}] 99",
            "execute if items entity bob hotbar.* stick[custom_data={stamp:9}]",
            "function audit:check"
        }) {
            guest.h.network.receive(guest.peers[1], guest.h.play("chat_command").string(text).take());
            guest.process();
            const auto packets = guest.collect();
            require(!guest.h.queue.size() && packets[0].size() == 2 &&
                    packets[1].empty() && packets[2].empty() && packets[3].empty(), text);
            for (const auto& p : packets[0]) messages.insert(messages.end(), p.begin(), p.end());
        }
        const bool modern = guest.h.bundle.protocol == 772;
        require(storage::sha256_hex(messages) == (modern ? "3541830d1de0dd217b044948dabb67abcd796dc6a331ccedee30cbc42a2fcf3b"
                                         : "3709197c7762cf71f22dfc7c3509c83cc0027d233124b5529e6ca02bc8ab0198"), "no inventory oracle for a guest");
        ItemCommandSession test(version, true, true, false, true, {}, true);
        test.run("@a hotbar.0 with stick[custom_data={stamp:9}] 4");
        auto& h = test.h;
        for (auto predicate : {"stick[custom_data={stamp:9}]X", "stick[custom_data={stamp:9},]",
                               "stick[damage=0b]", "stick[custom_data~{a:[1]}]", "*[!unknown]",
                               "stick[custom_data={stamp:9},missing]", "stick[custom_data={stamp:9}",
                               "stick[custom_data={stamp:9}] 0 extra"}) {
            const auto n = h.queue.next_admission();
            h.command(std::string("clear @a ") + predicate);
            h.command(std::string("execute unless items entity bob weapon ") + predicate + " run setblock 1 2 3 stone");
            test.process();
            require(h.queue.next_admission() == n, predicate);
        }
        test.collect();
        h.command("item replace entity carol hotbar.0 with coal");
        test.process();
        require(h.queue.size() == 1, "an earlier command is pending");
        h.command("clear @a stick[custom_data={stamp:9}] 2");
        test.process();
        require(h.queue.size() == 1, "no partial clear of the online audience");
        test.advance();
        require(test.stack(0, 36).count == 4 && test.stack(1, 36).count == 4 &&
                test.stack(2, 36).item == items::coal, "only the previously admitted command committed");
    }
}

CIRCUIT_TEST("quoted spaces survive tokenization and item filters reject extra conditions and trailing input") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, true, {}, true);
        test.run(R"(bob hotbar.2 with stick[custom_data={inner:{word:"a  b"}}] 2)");
        require(test.stack(1, 38).count == 2, "fixture stored in Bob's hotbar");
        auto& h = test.h;
        h.command(R"(clear bob stick[custom_data={inner: {word:"a  b"}}] 1)");
        test.advance();
        test.collect();
        require(test.stack(1, 38).count == 1, "the quantity follows the entire bracketed filter");
        h.command(R"(execute if items entity bob hotbar.* stick[custom_data~{inner: {word:"a  b"}}] run setblock 3 2 1 stone)");
        test.process();
        require(h.queue.size() == 1, "run starts after the quoted data");
        const auto& tables = *protocol::ContentTables::for_protocol(h.bundle.protocol);
        std::size_t consumed{};
        std::string input = "*[count=1";
        for (int i = 0; i < 15; ++i) input += ",custom_data";
        require(server::parse_item_filter(input + "]", tables, nullptr, consumed).has_value() &&
                !server::parse_item_filter(input + ",custom_data]", tables, nullptr, consumed),
                "the filter budget includes count");
        require(!server::parse_item_predicate("stick[custom_data={}]", tables),
                "the pre-v15 parser still rejects component filters");
    }
}

CIRCUIT_TEST("ordinary clients see unknown operator roots without resolving a target or executing a function") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, false);
        auto first = test.h.queue.next_admission();
        Bytes transcript;
        for (auto text : {
            "seed",
            "difficulty",
            "forceload query",
            "gamerule doDaylightCycle",
            "scoreboard objectives list",
            "time query daytime",
            "weather clear",
            "spawnpoint @s",
            "rotate @s 0 0",
            "tp @s 8.5 -60 6.5",
            "teleport @s 8.5 -60 6.5",
            "place template audit:test",
            "setblock 10 -60 6 minecraft:stone",
            "fill 10 -60 6 10 -60 6 minecraft:stone",
            "summon minecraft:item 10 -60 6",
            "xp query @s levels",
            "experience query @s points",
            "effect clear @s",
            "kill @s",
            "playsound minecraft:entity.arrow.shoot master @s",
            "stopsound @s",
            "particle flame",
            "say local",
            "title @s clear",
            "tellraw @s \"local\"",
            "recipe give @s *",
            "spectate",
            "attribute @s minecraft:max_health get",
            "item replace entity @s hotbar.0 with stick",
            "clear @s",
            "execute if entity @s",
            "gamemode survival",
            "give @s stick",
            "data get block 10 -61 6",
            "defaultgamemode survival",
            "function audit:absent",
            "bossbar list"
        }) {
            test.h.network.receive(test.peers[1], test.h.play("chat_command").string(text).take());
            test.process();
            auto& h = test.h;
            const auto packets = h.selected(test.peers[1], test.reads[1], {test.chat, test.slot});
            require(packets.size() == 2 && test.collect() == ItemCommandSession::Results{} &&
                    h.queue.next_admission() == first, text);
            for (const auto& bytes : packets) transcript.insert(transcript.end(), bytes.begin(), bytes.end());
            for (int i = 0; i < 20; ++i) test.advance(); // chat limit
            test.collect();
            first = h.queue.next_admission();
        }
        require(storage::sha256_hex(transcript) == (test.h.bundle.protocol == 772
                    ? "dc04ae555bcb817e813395d6e35b63b97eef8cd0ef2703c35ed7b4b84e2d11ae"
                    : "be9f875652a3bc5476f554df37631ad21021229d438897edb59300227f51de8b"),
                "all 37 operator names return the original unknown command and context packets");

        // Outside the local command subset the enclosing host retains its
        // previous policy. Public roots must not become operator-only here.
        for (auto text : {"audit_unsupported command", "enchant @s minecraft:power", "list", "help",
                          "me local", "msg alice local", "tell alice local", "w alice local"}) {
            test.h.network.receive(test.peers[1], test.h.play("chat_command").string(text).take());
            test.process();
            require(test.collect() == ItemCommandSession::Results{} && test.h.queue.next_admission() == first, text);
        }
        Host previous(version, player_rules);
        previous.join();
        previous.tick();
        previous.read = previous.network.delivered(previous.id).frames.size();
        for (auto text : {"xp query @s levels", "setblock 0 1 0 stone", "function audit:absent"}) previous.command(text);
        int received{};
        previous.sessions.process(previous.network, previous.out, *previous.engine,
            [&](auto, const auto&, const auto&) { ++received; });
        previous.out.flush();
        require(received == 3 && !previous.queue.size() &&
                previous.selected({previous.packet("system_chat")}).empty(), "old host dispatch stays unchanged");
    }
}

CIRCUIT_TEST("player inventory reads require an explicit path in the authorized v15 command graph") {
    // Project the two data branches together, removing the ability to
    // execute a complete player record at the target node.
    constexpr std::string_view hashes[2][2] = {
        {"1f6edba8d56e23861da62d51acf2106d38fb19cb05ef6ea69b0860f8ff1afc16",
         "c08be36a26ac590d9d8f9839e8b4a8c1047ba6998c237ba7e8694baef88b523d"},
        {"b84c1307f266245f6eb18782f568b4fbd6f23c73bb6100c237fb20d3fe40e59c",
         "07b2ff9415b7e2cc8b69a29bd08d6977c04c23a734983281c2275fc1ac1353de"}
    };
    constexpr view::ExtraCommands current{.effects = true, .spawnpoint = true, .recipes = true, .spectate = true,
        .attributes = true, .items = true, .clear = true, .default_mode = true, .give = true,
        .block_source = true, .block_target = true, .data = true, .player_data = true};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, player_rules);
        require(!view::operator_menu(bundle, 2, false, true, current).help, "no guest command directory");
        for (auto hidden : {view::operator_menu(legacy, 2, true, true, current),
                            view::operator_menu(bundle, 2, true, true, {.player_data = true})})
            require(hidden.help && !player_data_commands(*hidden.help) && !command_usage(*hidden.help, "data"),
                    "hidden player reads do not appear in help");
        const std::string block = "/data get block <targetPos> [<path>]";
        const std::string entity = "/data get entity <target> <path> [<scale>]";
        const auto previous = view::operator_menu(bundle, 2, true, true, {.data = true});
        require(previous.help && !player_data_commands(*previous.help) &&
                command_usage(*previous.help, "data get") == std::vector{block}, "block reads remain independent");
        for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
            const auto menu = view::operator_menu(bundle, level, true, true, current);
            require(menu.help && player_data_commands(*menu.help) &&
                    command_usage(*menu.help, "data get") == std::vector{entity, block} &&
                    storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][level.has_value()],
                    "both data branches retain the release-specific scale and target nodes");
        }
    }
}

void check_player_data(ItemCommandSession& group, std::initializer_list<std::string_view> inputs,
                std::string_view earlier, std::string_view later) {
    const auto before = group.h.queue.next_admission();
    Bytes transcript;
    for (auto text : inputs) {
        group.h.command(text);
        group.process();
        auto& source = group.h;
        const auto frames = source.selected(group.peers[0], group.reads[0], {group.chat, group.slot});
        require(!frames.empty() && group.collect() == ItemCommandSession::Results{} &&
                source.queue.next_admission() == before, text);
        for (const auto& packet : frames) transcript.insert(transcript.end(), packet.begin(), packet.end());
    }
    require(storage::sha256_hex(transcript) == (group.h.bundle.protocol == 772 ? later : earlier),
            *inputs.begin());
}

CIRCUIT_TEST("data get entity preserves release-specific inventory lists, held items and private errors") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true, true, true);
        auto& h = test.h;
        check_player_data(test, {
            "data get entity bob Inventory",
            "data get entity bob EnderItems",
            "data get entity bob SelectedItem",
            "data get entity bob SelectedItemSlot",
            "data get entity @s Inventory",
            "data get entity @a[name=carol,limit=1] Inventory"
        }, "a6326c2d0827eeffcdf26f55589a5d08f5a2df33d96947a506b04940f603c7a3",
           "facae8a888d9e54ee30f2adac341a736d567caba40485c94921ac59db829304e");
        test.run("bob hotbar.0 with minecraft:stick[custom_data={stamp:9}] 4");
        test.run("bob hotbar.2 with bow[damage=7]");
        test.run("bob hotbar.8 with apple 6");
        test.run("bob inventory.0 with arrow 11");
        test.run("bob inventory.26 with stone 3");
        test.run("bob weapon.offhand with shield");
        test.run("bob armor.feet with iron_boots");
        test.run("bob armor.legs with iron_leggings");
        test.run("bob armor.chest with iron_chestplate");
        test.run("bob armor.head with iron_helmet");

        // Ender chest writes are not local item commands. Seed two saved
        // slots without bypassing the real command for the reads below.
        auto state = h.engine->dump();
        const auto saved = std::ranges::find(state.players, test.key(1), &PlayerInventory::player);
        require(saved != state.players.end(), "Bob's saved inventory");
        saved->ender[0] = {items::stick, 2};
        saved->ender[26] = {items::apple, 9};
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        h.engine = runtime::server_engine_factory()(h.bundle, 7, options, &state);
        check_player_data(test, {
            "data get entity bob Inventory",
            "data get entity bob Inventory[0]",
            "data get entity bob Inventory[0].id",
            "data get entity bob Inventory[0].Slot",
            "data get entity bob Inventory[-1]",
            "data get entity bob Inventory[-1].id",
            "data get entity bob Inventory[{Slot:0b}].components.\"minecraft:custom_data\".stamp",
            "data get entity bob Inventory[0].count 2.5",
            "data get entity bob Inventory[-1].Slot -2.25",
            "data get entity bob Inventory[99]",
            "data get entity bob Inventory[1].missing",
            "data get entity bob Inventory[].id",
            "data get entity bob Inventory[0].id 1.5",
            "data get entity bob Inventory[{Slot:0}]",
            "data get entity bob Inventory[{Slot:2b}]",
            "data get entity bob Inventory[{Slot:-106b}]",
            "data get entity bob Inventory[{Slot:103b}]",
            "data get entity bob Inventory[{Slot:100b}]"
        }, "6ddf566024a70edbce617f0aef2bc9683b41d6b0e829432c82c9848e19a79e56",
           "be9f9f6bea1cc000ebf988bd1aecd3dbd8a2d6b1354ccdc193953421da755e06");
        check_player_data(test, {
            "data get entity bob equipment",
            "data get entity bob equipment.offhand",
            "data get entity bob SelectedItem",
            "data get entity bob SelectedItem.id",
            "data get entity bob SelectedItem.count 3.75",
            "data get entity bob SelectedItemSlot",
            "data get entity bob SelectedItemSlot 1.5",
            "data get entity bob EnderItems",
            "data get entity bob EnderItems[-1]",
            "data get entity bob EnderItems[{Slot:26b}].id"
        }, "83249f4a90ca4de25580005b99ee92e4a44d0514c44c37dc8da95a4511780451",
           "3e02ac7d993eb98076260d3c693f5e21c721947cf06e82709c40a80ae7a0fcd2");
        check_player_data(test, {
            "data get entity Bob SelectedItemSlot",
            "data get entity absent SelectedItemSlot",
            "data get entity @s SelectedItemSlot",
            "data get entity @a[name=bob,limit=1] SelectedItemSlot",
            "data get entity @a[name=bob] SelectedItemSlot",
            "data get entity @a SelectedItemSlot",
            "data get entity @e[type=item,limit=1] SelectedItemSlot"
        }, "3530df5b6a02aa151310e301090765d1fc6d3ae48c3c46fa3e4d605e0f14d971",
           "90e51eb12561c7d271c97646250324676151726d761b564f82b9da8d5e72b770");

        ItemCommandSession guest(version, false);
        check_player_data(guest, {
            "data get entity @s Inventory",
            "data get entity alice SelectedItem",
            "data get entity absent SelectedItem"
        }, "d150a412ae0c07977633da4d4da259d2ab1a90659ad1814c12383bedc9a54fb6",
           "b38101ddb12511dba88aac7097edc63e9fef92904b17f7923bf257bbb28435b8");

        h.network.receive(test.peers[1], h.play("set_carried_item").i16(2).take());
        test.advance();
        test.collect();
        check_player_data(test, {
            "data get entity bob SelectedItem",
            "data get entity bob SelectedItemSlot",
            "data get entity bob SelectedItem.components.\"minecraft:damage\""
        }, "1d87eaf89f012d20f81aaaa21fcecb58bc6b3453a3097f98d4ae7e8d1065fc4b",
           "85dc6a2522842b47b6a6986c2db21daf67be759a02ff2e3ee6e061a2f4e937b2");
        test.run("bob hotbar.2 with air");
        check_player_data(test, {
            "data get entity bob SelectedItem",
            "data get entity bob SelectedItemSlot"
        }, "7973174279583a032bf7c4690e2e65ce08a8838b3210dac22f5062709565ef6e",
           "9c2433fc94a5a98e716855186de059fe83461a5d502cf1095ca9e3824b196e39");
    }
}

CIRCUIT_TEST("equipment reads identify the first missing path and preserve per-version armor order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true, true, true);
        check_player_data(test, {
            "data get entity bob equipment",
            "data get entity bob equipment.feet",
            "data get entity bob equipment.legs",
            "data get entity bob equipment.chest",
            "data get entity bob equipment.head",
            "data get entity bob equipment.offhand"
        }, "5a42ad9fbe8618a9301a1005d54b6e4effc992f15b4a5fc44f1af0f7363ebbb0",
           "453f5ef70d1094f70c0f4596a1f869ca4dac7687a30cacb971ad6a6b82f6d5b5");
        test.run("bob weapon.offhand with shield");
        check_player_data(test, {
            "data get entity bob equipment",
            "data get entity bob equipment.head.id",
            "data get entity bob equipment.offhand",
            "data get entity bob equipment.offhand.id",
            "data get entity bob equipment.offhand.count -1.5"
        }, "caa62486c7f52539ff04b4cb7ad0c5fee70a40e62033240a50fe072fcf14f60e",
           "4da168a9be5db1fed9039476bc901b7c2a58dfaf69e2e2586ceba2b29d543a2c");
        test.run("bob armor.feet with iron_boots");
        test.run("bob armor.legs with iron_leggings");
        test.run("bob armor.chest with iron_chestplate");
        test.run("bob armor.head with iron_helmet");
        check_player_data(test, {
            "data get entity bob equipment",
            "data get entity bob equipment.feet",
            "data get entity bob equipment.feet.id",
            "data get entity bob equipment.legs",
            "data get entity bob equipment.legs.id",
            "data get entity bob equipment.chest",
            "data get entity bob equipment.chest.id",
            "data get entity bob equipment.head",
            "data get entity bob equipment.head.id",
            "data get entity bob equipment.offhand",
            "data get entity bob equipment.offhand.id",
            "data get entity bob equipment",
            "data get entity bob Inventory"
        }, "37b4dd8055ce3ce9badfa65cd3acabba92f8684d64f0f7fb059d973a3addd964",
           "3496fc2b6e378030abcaaf466a9c74f91d94be3ff7f4a485ca2644a3f6c5d677");
        test.run("bob weapon.offhand with air");
        check_player_data(test, {
            "data get entity bob equipment.offhand",
            "data get entity bob equipment.offhand.id",
            "data get entity bob equipment"
        }, "25848a94816c4535be870c9e451c5fd32b739f03e341c7b32186af3e4859a27a",
           "b46d8e30c7437a2c679f753757e7f458cf64ecc652784d808e2bc9ef891f92eb");
        test.run("bob armor.feet with air");
        test.run("bob armor.legs with air");
        test.run("bob armor.chest with air");
        test.run("bob armor.head with air");
        check_player_data(test, {
            "data get entity bob equipment",
            "data get entity bob equipment.head",
            "data get entity bob equipment.offhand"
        }, "25848a94816c4535be870c9e451c5fd32b739f03e341c7b32186af3e4859a27a",
           "d72303b5793cdd9172c38de15bd8ad79914550d577258593e5bee4dfeb329e3d");
    }
}

CIRCUIT_TEST("player data exposes the complete signed table seed before and after two enchantments") {
    // Two official menu selections per release, each followed by a reconnect.
    // The menu sends a short property, while the command returns an int.
    constexpr std::int32_t seeds[2][3] = {{0, 2031008442, 1184702030}, {0, -604423688, 1650852438}};
    constexpr std::string_view messages[2][3] = {
        {"944edea0121e04b9587f3b76edf5b735c140dc84c609a932f5ea42d8b118786e",
         "d1436e8941c64ef6b3922b79b1998702672c8f18d2784f6d45a7ae25b07cd4f9",
         "aa12640a6ad24b86d6d197a3717ac1e1845d2994d5ba261df8aa0f831eec77ba"},
        {"3260c083970a80190b41f115bbd061cffe8369022ef7b97ac596034639e0a1c3",
         "baf49365d6a12a1f82c97257d2b54fa08708dc170c2efd5729b0522b0a7c5dd2",
         "2aaaee217aa239a528068df950f06385e412533646968541038e4178b15fe38a"}
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession first(version, true, true, false, false, {}, true, true, true, true, true);
        const bool modern = first.h.bundle.protocol == 772;
        check_player_data(first, {"data get entity alice XpSeed"}, messages[0][0], messages[1][0]);
        auto state = first.h.engine->dump();
        for (int round : {1, 2, 0}) {
            auto who = std::ranges::find(state.players, first.key(0), &PlayerInventory::player);
            require(who != state.players.end(), "original actor");
            who->xp_seed = seeds[modern][round];
            storage::Checkpoint cp{version, std::string(portal_rules), 7, state, {}};
            const auto cold = storage::decode_checkpoint(storage::encode_checkpoint(cp)).value();
            ItemCommandSession next(version, true, true, false, false, {}, true, true, true, true, true, true, &cold.state);
            check_player_data(next, {"data get entity alice XpSeed"}, messages[0][round], messages[1][round]);
            state = next.h.engine->dump();
        }
    }
}

CIRCUIT_TEST("player data never reaches a stale, unverified or unavailable inventory") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true, true, true);
        ItemCommandSession untrusted(version, true, true, true, false, {}, true, true, true, true, true);
        const auto refuse = [](ItemCommandSession& group, std::string_view text) {
            const auto before = group.h.queue.next_admission();
            group.h.command(text);
            group.process();
            const auto frames = group.collect();
            require(group.h.queue.next_admission() == before && frames[0].size() == 1 &&
                    !contains_key(frames[0].front(), "commands.data.entity.") &&
                    frames[1].empty() && frames[2].empty() && frames[3].empty(), text);
        };
        refuse(untrusted, "data get entity carol Inventory");
        refuse(test, "data get entity bob");
        refuse(test, "data get entity bob xp_seed");
        refuse(untrusted, "data get entity carol XpSeed");
        refuse(test, "data get entity bob Inventory[0] 1 1");
        refuse(test, "data get entity bob Motion");
        test.run("bob hotbar.0 with stick 5");
        test.h.command("item replace entity bob hotbar.0 with apple");
        test.process();
        require(test.h.queue.size() == 1, "pending replacement");
        refuse(test, "data get entity bob Health");
        refuse(test, "data get entity bob XpSeed");
        refuse(test, "data get entity bob Pos");
        refuse(test, "data get entity bob SelectedItem");
        refuse(test, "data get entity bob Inventory[0].count");
        test.advance();
        test.collect();
        test.h.network.receive(test.peers[1], test.h.play("set_carried_item").i16(2).take());
        test.process();
        refuse(test, "data get entity bob SelectedItemSlot");
        test.advance();
        test.collect();
        test.h.command("data get entity bob Inventory[0].id");
        test.process();
        const auto response = test.collect();
        require(response[0].size() == 1 && contains_key(response[0].front(), "minecraft:apple"),
                "the next published view replaces the old stack");
        test.h.queue.admit(PlayerMove{test.key(1), spawn, 25, -10, true}).value();
        refuse(test, "data get entity bob Rotation");
        refuse(test, "data get entity bob Pos[0]");
        refuse(test, "data get entity bob XpP");
        require(test.h.queue.size() == 1, "only the original movement is pending");
    }
}

CIRCUIT_TEST("experience bottle commands preserve custom data, stack limits and private slot updates") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, true, {}, true, true, true, true, true);
        ItemCommandSession guest(version, false);
        // Both official traces use the same three players. Check each recipient's
        // ordered command replies and slot packets, including empty responses.
        test.record("data get entity bob Inventory");
        test.record("item replace entity bob weapon.mainhand with minecraft:experience_bottle 3");
        test.record("data get entity bob SelectedItem");
        test.record("data get entity bob Inventory");
        test.record("data get entity bob SelectedItem.id");
        test.record("data get entity bob SelectedItem.count 1.5");
        test.check("87b2d99c01448035d53f7a5d5af2813cf7a717e20d98c98c5c2a001e77e17e1d",
                    "bf7fd1d8689d42edff4c7b34c227ecd60c5a5745c006a6de1a21fed456ce4b54");
        require(test.stack(1, 36) == ItemStack{items::experience_bottle, 3}, "initial stack");

        test.record("item replace entity bob weapon.offhand with minecraft:experience_bottle[custom_data={probe:1b}] 3");
        test.record("data get entity bob Inventory");
        test.record("data get entity bob equipment");
        test.record("data get entity bob equipment.offhand");
        test.record("data get entity bob Inventory[{Slot:-106b}].components.\"minecraft:custom_data\".probe");
        test.record("data get entity bob equipment.offhand.components.\"minecraft:custom_data\".probe");
        test.record("item replace entity carol hotbar.0 from entity bob weapon.offhand");
        test.record("data get entity carol SelectedItem");
        test.check("1068f42a0f00811bcdaa2b2ac733542a302728636142670de000faf28f35eec6",
                    "b769c5830209d9ce931665247788b259f63a9cd5537729e3b295c4d2fbec133d");
        const auto custom = test.stack(1, 45);
        require(custom.item == items::experience_bottle && custom.count == 3 &&
                custom.components.added().size() == 1 && test.stack(2, 36) == custom, "exact offhand copy");

        test.record("clear bob minecraft:experience_bottle 0");
        test.record("clear bob experience_bottle[custom_data={probe:1b}] 0");
        test.record("clear bob experience_bottle[custom_data={probe:1}] 0");
        test.record("execute if items entity bob weapon.mainhand minecraft:experience_bottle");
        test.record("execute if items entity bob weapon.offhand experience_bottle[custom_data={probe:1b}]");
        test.check("04d38019846f3e45a6e8aec7c85332a7cb8f67fd4412d8040cd720d6a9ae977e",
                    "7e034185fc1ef5fbed63df907b1439773380f712480fb03371bc8db3e94ab4c9");
        require(test.stack(1, 45) == custom, "predicates leave the offhand intact");

        test.record("give bob minecraft:experience_bottle 65");
        test.record("data get entity bob Inventory");
        test.record("give bob experience_bottle 6401");
        test.record("data get entity bob Inventory");
        test.check("a579d44190f4a68957c9b9a592eae9d988431cbc839374bdd3f0c7b86b0c1781",
                    "4061f274290510bb6a4cdf1a3fb4db16cee3fd9d28fbcee6cea51a995e8d50c6");
        require(test.stack(1, 36) == ItemStack{items::experience_bottle, 64} &&
                test.stack(1, 37) == ItemStack{items::experience_bottle, 4} && test.stack(1, 45) == custom,
                "only the plain bottles stack together");

        const auto first = guest.h.queue.next_admission();
        guest.record("give @s experience_bottle 2", 1);
        guest.record("item replace entity carol weapon.mainhand with experience_bottle", 1);
        guest.record("data get entity bob Inventory", 1);
        guest.record("clear @s experience_bottle", 1);
        guest.check("aa0a49b291735bc543b1327894c88975c443779276c4ceec01305a34b42d7557",
                     "53490cbbe55e5815e5f2a0d1bbacb9b330f5c5c4e5695222de947c8e4ecb0b7e");
        require(guest.h.queue.next_admission() == first, "no guest mutation");

        test.record("data get entity bob Inventory");
        test.record("clear bob experience_bottle[custom_data={probe:1b}] 2");
        test.record("data get entity bob Inventory");
        test.record("data get entity bob equipment.offhand");
        test.check("5255e5711cbbb34a44179f0a82521e2de38bdbc6730bdfaa5742ba91d1947f74",
                    "be641f64bb9fd2cb92544ed22ab1e98f2e59288404ab1a78a10c5573525f7e37");
        auto last = custom;
        last.count = 1;
        require(test.stack(1, 45) == last, "partial clear retains the byte tag");

        test.record("clear bob experience_bottle");
        test.record("data get entity bob Inventory");
        test.record("data get entity bob SelectedItem");
        test.record("data get entity bob equipment.offhand");
        test.record("data get entity carol SelectedItem");
        test.check("01a468f85c929bb0fae6f45fd0f6b27706fc35106b1c8c13e795084c1ae49144",
                    "fe637f38305b86f8491e710e3667840278671a68932da592acc70e0367a2f870");
        require(test.stack(1, 36).empty() && test.stack(1, 37).empty() &&
                test.stack(1, 45).empty() && test.stack(2, 36) == custom, "only Bob's bottles are cleared");
    }
}

CIRCUIT_TEST("published player levels, fractional progress and vitals use saved tag types and scaling") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true, true, true);
        auto& h = test.h;
        const auto apply = [&](std::string_view text) {
            h.command(text);
            test.advance();
            test.collect();
        };
        check_player_data(test, {
            "data get entity bob XpLevel",
            "data get entity bob XpTotal",
            "data get entity bob XpP",
            "data get entity bob Health",
            "data get entity bob AbsorptionAmount",
            "data get entity bob Air",
            "data get entity bob Fire"
        }, "3b8f0c8bd88a324756448463f4e2b3886740d404821c9cb455e5d52f9642ad36",
           "72915149d0c673b7f8bc2a8751f4f0e6b88f0b2c4eaf3d5c2c7ca59c3324660a");
        check_player_data(test, {
            "data get entity bob foodLevel",
            "data get entity bob foodSaturationLevel",
            "data get entity bob foodExhaustionLevel",
            "data get entity bob foodTickTimer",
            "data get entity bob SleepTimer",
            "data get entity bob playerGameType",
            "data get entity bob Dimension",
            "data get entity bob PortalCooldown",
            "data get entity bob seenCredits"
        }, "9de3f30005dc66e05a6150fd64e40aec1f42e2938b27122459ec151058a8f5e6",
           "4a82718460595aaefdc6e9990a21051af4ed33eb829a5fb75846a661d29c6cf9");
        check_player_data(test, {
            "data get entity bob XpP 10",
            "data get entity bob XpLevel -2",
            "data get entity bob Health -1.25",
            "data get entity bob Air 0.4",
            "data get entity bob Fire -0.5",
            "data get entity bob foodSaturationLevel 3",
            "data get entity bob foodLevel -1.25",
            "data get entity bob Dimension 1"
        }, "655a982afa685f25229db533acd949d7efd6d9d952eae4c61d7f64720f02b5d8",
           "15983ddde5406f66263c51fb962fac8d7e8849cb5f45cf81ff585a81030beb89");
        check_player_data(test, {
            "data get entity @s playerGameType",
            "data get entity @s Health",
            "data get entity @s Dimension"
        }, "11d603b9d0b02511dd5a7ad234ec49bec57a8dd33a32eba2d491c2f99f0dabce",
           "7ac11e703c95cef47bda7f4b4bd32c80caaf118568bb60dbac2927e4ab201230");
        apply("xp add bob 16 points");
        // The residual at the level boundary is positive in both releases.
        // A negative scale must floor this tiny value to minus one.
        check_player_data(test, {
            "data get entity bob XpLevel",
            "data get entity bob XpTotal",
            "data get entity bob XpP",
            "data get entity bob XpP 100",
            "data get entity bob XpP -3.5",
            "data get entity bob XpTotal 1.25"
        }, "8b91472fa4259ef0ba85e1d400be88f38ea510a24200b9676fb2a8213d096db5",
           "67d2143ee0742bcd26e0486fbe0ba6bd9f73b88e909fc90259b471ae6a1a6103");
        check_player_data(test, {
            "data get entity bob XpP",
            "data get entity bob XpP -1",
            "data get entity bob XpP 1000000000",
            "data get entity bob XpLevel",
            "data get entity bob XpTotal"
        }, "4818d13a32aa393658a0f32294fe5705f7e3e8a9166347229f4704cf7409147c",
           "ef9aa83891e43fc6253a762d049c019467c04f413508ac5fd12c40f88a158348");
        apply("experience set bob 34 levels");
        apply("xp set bob 7 points");
        check_player_data(test, {
            "data get entity bob XpLevel",
            "data get entity bob XpTotal",
            "data get entity bob XpP",
            "data get entity bob XpP 1000",
            "data get entity bob XpP -3.5",
            "data get entity bob XpLevel -1.5"
        }, "e8c69c6b2fd598fa5099923aae67fb95fe8f8a27451582f32922641f9acf9997",
           "273c2e9b4458e9a52a84c9af9dde12343e158696a2c3d1ba4329a93f00045541");
        apply("gamemode adventure bob");
        check_player_data(test, {
            "data get entity bob playerGameType",
            "data get entity bob playerGameType -2.5",
            "data get entity bob Health"
        }, "6c8e58804a6b6e503277b317574b1fc71b7549aa3404b5dc4599f6497369d631",
           "cf9f4ccf01ae178224cc6c556d5709a103cfbde10fd0b07b11f7e705f29466f5");
        check_player_data(test, {
            "data get entity carol XpLevel",
            "data get entity carol XpTotal",
            "data get entity carol XpP",
            "data get entity carol Health",
            "data get entity carol playerGameType"
        }, "c89ea73f10fdafc635b538bff852c32a7db92b12aac77d8e4d97bcfc38699c74",
           "d40cab58f5d92656e68550a2d2600baa714d1da8c6b05c12370e1940f9a196e7");
        ItemCommandSession guest(version, false);
        check_player_data(guest, {
            "data get entity bob Health",
            "data get entity alice Pos",
            "data get entity @s XpP"
        }, "f90443e8e752a5ea42a3c0fdf46542cc111f06947e153a8854a7b7ebe93850e7",
           "3a71a7d44d6459227a313e93479114127bf4a2331bb8ca7cc77f24618398a86a");
    }
}

CIRCUIT_TEST("player coordinates preserve indexed reads, negative floors and versioned fall distance") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        ItemCommandSession test(version, true, true, false, false, {}, true, true, true, true, true);
        auto& h = test.h;
        // Use the published post-teleport values from the captures. In the
        // second run the client's position has already rounded on the wire.
        const auto snapshot = [&](Vec3 position, float yaw, float pitch, float health) {
            auto state = h.engine->dump();
            const auto saved = std::ranges::find(state.players, test.key(1), &PlayerInventory::player);
            require(saved != state.players.end() && saved->avatar.has_value(), "saved target");
            auto& avatar = *saved->avatar;
            avatar.position = position;
            for (auto& dimension : state.levels)
                for (auto& presence : dimension.presences)
                    if (presence.player == saved->player) presence.position = position;
            avatar.yaw = yaw;
            avatar.pitch = pitch;
            avatar.living.health = health;
            avatar.on_ground = true;
            runtime::EngineOptions options;
            options.overworld_floor_y = -61;
            h.engine = runtime::server_engine_factory()(h.bundle, 7, options, &state);
        };
        snapshot({9.5, -60, 6.5}, 26.25f, -7.5f, 20.f);
        check_player_data(test, {
            "data get entity bob fall_distance",
            "data get entity bob FallDistance",
            "data get entity bob OnGround"
        }, "c4447db8943eb546c1a4d165ed1f6a6e9669339d368d043ab0f294301b7a8288",
           "c2f6153fcb2689378b7ca6493bca69679301116de80d4efa4d3641cf301856e2");
        check_player_data(test, {
            "data get entity bob Pos",
            "data get entity bob Pos[0]",
            "data get entity bob Pos[1]",
            "data get entity bob Pos[-1]",
            "data get entity bob Pos[0] 1.25",
            "data get entity bob Pos[1] -1.5",
            "data get entity bob Pos[2] -2.3",
            "data get entity bob Pos[]",
            "data get entity bob Pos[3]",
            "data get entity bob Pos[-4]",
            "data get entity bob Pos 1"
        }, "0389103506ecccce12055b694ba1dd7c242e5c2c4152ffaa01f263282c4b1b2d",
           "4e65b9974e7b19acaf1b06ac3b096f96018df1d8ed1c00a9a513344bcfddb5c0");
        check_player_data(test, {
            "data get entity bob Rotation",
            "data get entity bob Rotation[0]",
            "data get entity bob Rotation[-1]",
            "data get entity bob Rotation[1] 0.25",
            "data get entity bob Rotation[]",
            "data get entity bob Rotation[2]",
            "data get entity bob Rotation 2",
            "data get entity bob Dimension"
        }, "38d9f3ba92d80ef8d6dd525dd8135d393b57c80abcadc4913192d492ac12870d",
           "0309f2209680704a672ef42975b3a861767de632644934c7403ffc23e0e45de0");
        snapshot({9.999999999998899E-5, -60, 0.0010000000000000009}, 1.0E-4f, -0.5f, 18.75f);
        check_player_data(test, {
            "data get entity bob Health",
            "data get entity bob Health 2",
            "data get entity bob Health -0.5",
            "data get entity bob Health",
            "data get entity bob AbsorptionAmount",
            "data get entity bob Air",
            "data get entity bob Fire"
        }, "b802326f21f86c8bbce081be5cf34fc09ac9e481653adb493c9d4e17cd69a803",
           "eb861ab941da07bd0730a6d18dff333da83aadbc17554dfe051b735dc8713761");
        check_player_data(test, {
            "data get entity bob Pos",
            "data get entity bob Pos[0]",
            "data get entity bob Pos[2]",
            "data get entity bob Rotation",
            "data get entity bob Rotation[0]",
            "data get entity bob Rotation[-1]",
            "data get entity bob Pos[0] 10000",
            "data get entity bob Pos[2] -1000"
        }, "e1140f885ce72b359b2a9eea2a60d207b698b15b0f168522bf6eb6187738201c",
           "f7e8d353ab88aefc5b972a11da6ee3b114a5cd831d5b58e49561f520bde6b610");
        check_player_data(test, {
            "data get entity bob Pos[{Slot:0b}]",
            "data get entity bob Rotation[{Slot:0b}]",
            "data get entity bob Pos[-5].x",
            "data get entity bob Rotation[].y",
            "data get entity bob Health.foo"
        }, "b7be679fa9204d1640bc3c4ac74033a8934944a54d02bbba70cba80562d4bec0",
           "3e62736dd063214b4256e75b37c1222629a900256f3955263b0b96431a4e9e96");
    }
}

struct TravelDataSession : ItemCommandSession {
    explicit TravelDataSession(const char* version, const WorldDump* saved = nullptr)
        : ItemCommandSession(version, true, true, false, false, {}, true, true, true, true, true, true, saved) {}

    void apply(std::string_view text) {
        h.command(text);
        advance();
        collect();
    }

    void confirm(int id) {
        h.network.receive(peers[1], h.play("accept_teleportation").varint(id).take());
        advance();
        collect();
        require(!sessions.find(peers[1])->awaiting_position, "confirmed Bob's position");
    }

    void die_and_return(DimensionId level) {
        h.queue.admit(PlayerHurt{key(1), 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}, level).value();
        advance();
        collect();
        require(h.engine->player(key(1))->avatar->living.dead, "Bob died");
        h.network.receive(peers[1], h.play("client_command").varint(0).take());
        for (int i = 0; i < 4 && h.engine->player(key(1))->avatar->living.dead; ++i) {
            advance();
            collect();
        }
        require(!h.engine->player(key(1))->avatar->living.dead, "returned to Bob's spawn point");
        confirm(3);
    }
};

void check_spawn_data(ItemCommandSession& test, std::string_view earlier, std::string_view later) {
    check_player_data(test, {
        "data get entity bob SpawnX",
        "data get entity bob SpawnY",
        "data get entity bob SpawnZ",
        "data get entity bob SpawnAngle",
        "data get entity bob SpawnForced",
        "data get entity bob SpawnDimension",
        "data get entity bob respawn",
        "data get entity bob respawn.pos",
        "data get entity bob respawn.pos[0]",
        "data get entity bob respawn.pos[-1]",
        "data get entity bob respawn.dimension",
        "data get entity bob respawn.forced",
        "data get entity bob respawn.angle",
        "data get entity bob respawn.yaw",
        "data get entity bob respawn.pitch"
    }, earlier, later);
}

void check_death_data(ItemCommandSession& test, std::string_view earlier, std::string_view later) {
    check_player_data(test, {
        "data get entity bob LastDeathLocation",
        "data get entity bob LastDeathLocation.pos",
        "data get entity bob LastDeathLocation.pos[0]",
        "data get entity bob LastDeathLocation.pos[1]",
        "data get entity bob LastDeathLocation.pos[-1]",
        "data get entity bob LastDeathLocation.pos[]",
        "data get entity bob LastDeathLocation.pos[3]",
        "data get entity bob LastDeathLocation.dimension"
    }, earlier, later);
}

CIRCUIT_TEST("player data keeps personal spawn and death dimensions distinct through a checkpoint") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        TravelDataSession test(version);
        auto& h = test.h;
        check_spawn_data(test, "4f28636e05ffad48c09d8a6c69fbf1399f2ac55e2ce07ead195611a8079c4ca1",
                         "28b9ac939b23d2096a39db5cde634b26b10409e785b2353de8bdc49606e00f60");
        check_death_data(test, "195f510f0bfacddd25c51648bc3dd45f56c133490fa024ac343aeb8f3f227942",
                         "2998b08169056b2e0f280e08bb7ec7bc6ffbbd6717350e175134540b98b2354f");
        check_player_data(test, {
            "data get entity @a Dimension",
            "data get entity @a[name=bob,limit=1] Dimension",
            "data get entity absent LastDeathLocation"
        }, "601e1887b72d175c69da9fb8fb9109835d21d5b1497a92b1d345d39a795df76c",
           "0476cd3c719f6e39b13f14b916a809e3a473e9c12b5e3d8f97d27ed95f37415a");
        test.apply("gamerule keepInventory true");
        test.apply("spawnpoint bob 8 -60 6 87.5");
        test.apply("xp add bob 16 points");
        check_spawn_data(test, "5ae1e4d09122bf18086fd9545654c84ac03e5f8b7e06722a6f39f3cc4f1807bc",
                         "62cb422be29f81f532129ae894109744d8cb4976a9052070afb1831fc130ac02");
        check_player_data(test, {
            "data get entity bob LastDeathLocation",
            "data get entity bob LastDeathLocation.pos",
            "data get entity bob XpLevel",
            "data get entity bob XpP"
        }, "4c2cb4894a0fcd088df5110660b0124974a19f6fd43135be1cb5b31b7da488de",
           "eb0a1b7f4b70de7788caaab85011839aa3bece57bbd962f5c57e01df420205b0");
        test.apply("execute in minecraft:the_nether run tp bob 3.5 128 4.5 26.25 -7.5");
        require(test.sessions.find(test.peers[1])->awaiting_position, "transfer sent");
        test.confirm(2);
        check_player_data(test, {
            "data get entity bob Dimension",
            "data get entity bob Pos",
            "data get entity bob Rotation",
            "data get entity bob SpawnX",
            "data get entity bob SpawnDimension",
            "data get entity bob respawn",
            "data get entity bob LastDeathLocation",
            "data get entity bob XpLevel",
            "data get entity @a[name=bob,limit=1] Dimension",
            "data get entity carol Dimension"
        }, "baa1d538da0a203f83c688ff668ae6bd4ab8185632343e98dbfbc082ff6a353d",
           "45f1cb9198655c1079e55aa56b23f20cf67cb413b2f1c3529d88bf6f2b91c906");
        test.die_and_return(DimensionId::the_nether);
        check_death_data(test, "9dd5c15b920d74c2b320d599e90c321122cb1c114582f3910b796feff3317fdb",
                         "745033fa65bf63997af21fe6529923c2022f758a629ce0484443452817f99fa0");
        check_player_data(test, {
            "data get entity bob Dimension",
            "data get entity bob Pos",
            "data get entity bob Rotation",
            "data get entity bob XpLevel",
            "data get entity bob XpP",
            "data get entity carol LastDeathLocation",
            "data get entity @a[name=bob,limit=1] LastDeathLocation"
        }, "4a7668f2fd1f8e72dabceb32a2b274a3a2142fcb738d79a8c873d54da993fa5c",
           "5613407f37475b024039b48c67a499f1969614817c715be539f1a7fe2dceb844");
        h.network.leave(test.peers[1]);
        test.advance();
        test.collect();
        check_player_data(test, {
            "data get entity bob LastDeathLocation"
        }, "573c549d40c9d595c208360f98cab6b1c34619be65199e0948f49b9b8dcfffab",
           "f4e8f0cad57d666fc2e9186ce1fb11902292250d963b4c2a0b562ade03d7c2b6");
        storage::Checkpoint saved{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto restored = storage::decode_checkpoint(storage::encode_checkpoint(saved)).value();
        TravelDataSession reopened(version, &restored.state);
        check_player_data(reopened, {
            "data get entity bob LastDeathLocation",
            "data get entity bob LastDeathLocation.dimension",
            "data get entity bob SpawnX",
            "data get entity bob respawn",
            "data get entity bob Dimension"
        }, "3db64271e020f37f4062ca396e79e869563b7364918ddd36e6117ae32cfea0b4",
           "0bbf7f4e724c6d90fbce3c98170e88708520087f8c54191237ff8a7c02a4f621");
        check_death_data(reopened, "9dd5c15b920d74c2b320d599e90c321122cb1c114582f3910b796feff3317fdb",
                         "745033fa65bf63997af21fe6529923c2022f758a629ce0484443452817f99fa0");
        check_spawn_data(reopened, "5ae1e4d09122bf18086fd9545654c84ac03e5f8b7e06722a6f39f3cc4f1807bc",
                         "62cb422be29f81f532129ae894109744d8cb4976a9052070afb1831fc130ac02");
        check_player_data(reopened, {
            "data get entity bob Dimension",
            "data get entity bob Pos",
            "data get entity bob Rotation",
            "data get entity bob XpLevel",
            "data get entity bob XpP",
            "data get entity carol LastDeathLocation",
            "data get entity carol SpawnX",
            "data get entity carol respawn",
            "data get entity carol Dimension",
            "data get entity carol XpLevel"
        }, "40e3aefae0b5c7b55674b11cbf9159519de62c3420aa57e007f1f3aa9ded6480",
           "9834e31cddbc5c0f0ef55d9f8aebeb6fb93f1839ef41d04198f09dcc336a9a6d");
        reopened.apply("spawnpoint bob -3 -60 4 -12.5");
        check_spawn_data(reopened, "8a93b53c0a691603c94df0a13c81b8f8cc42b2194652b1575a05c0d014e751c5",
                         "14f49d286dacf40ac5e439dd3b1df4dca05b5727a8ae19755aa5de73c7ccac42");
        check_player_data(reopened, {
            "data get entity bob LastDeathLocation"
        }, "40b7d2f8e3034c3209580da3091879a48553b24b18a3fb21cc2d46997449e687",
           "9314ca8a0993891258c257d57de2889e3acfed41058f6b2df3ef38cdd2e2df06");
        ItemCommandSession guest(version, false);
        check_player_data(guest, {
            "data get entity bob SpawnX",
            "data get entity @s LastDeathLocation"
        }, "63a5065f472bf37d3bd7ee70c44c26b451dff5fa58c0b3994dbfd60855bede1d",
           "b9f919c6c5c5931e47a2f28a257599d10a74c716c636f12b8f8b29a6e9e6725f");
    }
}

CIRCUIT_TEST("player spawn defaults and integer position paths follow each release") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        TravelDataSession test(version);
        test.apply("spawnpoint bob 8 -60 6");
        check_spawn_data(test, "dd81e96fe88bbb3223891337bbc4927350b87beb7b669746479a8519594e4ee6",
                         "609291f188c16077324083785a33270668ed5106e88c2f79272f09c6d5191a5a");
        test.apply("execute in minecraft:the_nether run spawnpoint bob 3 128 4 15");
        check_spawn_data(test, "a03ec2e18874e05e21d2b755ead4f7e30ddeabebcfbb1076e5f383e7bfd5a1e8",
                         "79b6de2f464f88fd6d5d7c8284140ee4b016320bf4a2e0460cc7d69ee6f37dc9");
        test.apply("execute in minecraft:the_end run spawnpoint bob -2 65 3 0");
        check_spawn_data(test, "d6c6ddcec2243c49dd886a6cf7287304cadfc20ecea8452674c6acde5e88c89a",
                         "2f68ec1797ef48cbcee9eac6c94c2ed11e8dc90a2cb6b3950cd4353e85e72811");
        test.apply("spawnpoint bob 8 -60 6 0");
        test.apply("tp bob -1.25 -60 2.75 123 -1");
        test.confirm(2);
        test.die_and_return(level);
        check_death_data(test, "7bf5d74830c0e3bf37c96965e7db2acdae3429e714a8188e0e2d0825b4822cb0",
                         "729f1ed041e2f4cc81d674d1712e40e6cb34fc16fe6fd94de4f2c4b37268f7d7");
        check_player_data(test, {
            "data get entity bob respawn",
            "data get entity bob respawn.pos",
            "data get entity bob respawn.angle",
            "data get entity bob Dimension",
            "data get entity bob LastDeathLocation.pos[0] 1.25",
            "data get entity bob LastDeathLocation.pos[2] -2.25",
            "data get entity bob LastDeathLocation.pos 3",
            "data get entity bob LastDeathLocation 1",
            "data get entity bob LastDeathLocation.pos[-4]",
            "data get entity bob LastDeathLocation.pos[{Slot:0b}]",
            "data get entity bob LastDeathLocation.pos[0].x",
            "data get entity bob respawn.pos[]",
            "data get entity bob respawn.pos[1] -1.5",
            "data get entity bob SpawnX 1.25"
        }, "774635def350fe342c9236609e27cc8521f1b76925fdb64f131912acea103973",
           "84831068fde5a7bd4670133911d237ee4ebdfcff06a2749edb78ee7ee4d7d902");
        // The captured bed click produced an unforced point at the head.
        auto state = test.h.engine->dump();
        const auto saved = std::ranges::find(state.players, test.key(1), &PlayerInventory::player);
        require(saved != state.players.end() && saved->avatar.has_value(), "saved target");
        saved->avatar->respawn = gameplay::RespawnPoint{level, {9, -60, 4}, 0, false};
        TravelDataSession bed(version, &state);
        check_spawn_data(bed, "3ae95be8a35a63db38fd806326c89a432214a1e688efdb80a14ac92363130c40",
                         "1035f5b986cd4942e7edc34367ac5bacffe8b17bcfc44a228c3261fd47344ed7");
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit;
using namespace circuit::test;
using Frames = std::vector<protocol::Bytes>;

CIRCUIT_TEST("storage declarations retain the release-specific command graph and restrict player copies to paths") {
    // Prune unimplemented branches from the two operator declarations.
    // Clear the terminal flag where a whole player record is unavailable.
    constexpr std::string_view hashes[2][2] = {
        {"d97e9693cdb4c442edda41954ce793091facc89c464bbc8a866f62edbb905aee",
         "a7fad72f04befbcfedba92bb350eeb85c73d5dbaa2acb649ce112cc323510b45"},
        {"3374c0630d1acbd85e63500bc91fad7381076b60dd45d638351e22bfa577901c",
         "7dc094b9a492469e617b94b506bee6001faf0cab5e8595c8c64fe4aa50c63516"}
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
                            bool enabled = true)
        : host(version, portal_rules, saved), sessions(host.bundle, [&] {
            view::Sessions::Config config{2, 2, 1, 64, 1000, avatar::start};
            config.allow_local_commands = allowed;
            if (allowed) {
                auto menu = view::operator_menu(host.bundle, 2, true, false,
                    {.items = true, .give = true, .block_source = true, .block_target = true,
                     .data = true, .player_data = true, .storage = enabled});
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
    void tick() {
        process(*host.engine);
        sessions.prepare_tick(*host.engine);
        host.engine->advance(host.queue.drain());
        publish(*host.engine);
    }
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
} // namespace

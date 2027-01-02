// SPDX-License-Identifier: AGPL-3.0-only
// The commands of replay tag 303 against conversations with official servers.
#include "command_exchange.hpp"
#include "../../src/server/anvil_schedule.hpp"
#include "../../src/server/text_component.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <unistd.h>

namespace circuit::test::exchange {
namespace {
// The world is written to a checkpoint, read back and opened. Both worlds
// then run on without input and must keep equal hashes.
void reopen(const Server& server, int ticks = 0) {
    const auto image = [&](const WorldDump& state) {
        return storage::encode_checkpoint({std::string(server.bundle.id), std::string(portal_rules), 1, state, {}});
    };
    const auto state = server.engine->dump();
    const auto back = storage::decode_checkpoint(image(state));
    require(back.has_value(), back ? "" : "unreadable checkpoint: " + back.error());
    const auto opened = runtime::server_engine_factory()(server.bundle, 1, server.options, &back->state);
    require(opened->dump() == state, "the same world");
    for (int i = 0; i < ticks; ++i) {
        server.engine->advance({});
        opened->advance({});
        require(storage::sha256_hex(image(server.engine->dump())) == storage::sha256_hex(image(opened->dump())),
                std::format("equal hashes after {} ticks", i + 1));
    }
}

// The second version runs even when the first one differs. Every
// conversation ends with a world that can be saved.
void both(const std::string& name, bool ranked = false, const std::string& pack = "pack", int first = 0) {
    std::string failures;
    for (const bool modern : {false, true}) {
        const auto data = content(modern, pack);
        if (!data) continue;
        const std::string version = modern ? "1.21.8" : "1.21.4";
        try {
            Server server(("java-" + version).c_str(), data, ranked ? ranks() : nullptr);
            const auto keep = [&](auto step) {
                try {
                    step();
                } catch (const std::exception& error) {
                    failures += std::string(failures.empty() ? "" : "\n") + error.what();
                }
            };
            // Creatures draw from their own ids. Where a recording holds
            // one of two fates (an unwatched husk in water leaves or turns:
            // tests/sim/natural_birth_cases.cpp), the world begins at ids
            // that draw the recorded one.
            for (int i = 0; i < first; ++i) (void)server.command("summon marker 0 -60 0");
            if (first) (void)server.command("kill @e[type=marker]");
            keep([&] { replay(server, name + "-" + version); });
            keep([&] { reopen(server, 3); });
        } catch (const std::exception& error) {
            failures += std::string(failures.empty() ? "" : "\n") + error.what();
        }
    }
    require(failures.empty(), failures);
}

// A server with its data for each version, or nothing without the jars.
template <class Check> void on_both(Check check) {
    for (const bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        Server server(modern ? "java-1.21.8" : "java-1.21.4", data);
        check(server, modern);
    }
}

std::string joined(const std::vector<std::string>& lines) {
    std::string out;
    for (const auto& line : lines) out += line.substr(0, 300) + "\n";
    return out;
}

// Runs a command in a command block, then saves the world.
std::int32_t in_block(Server& server, const std::string& command) {
    std::string text;
    for (const char c : command) {
        if (c == '"' || c == '\\') text += '\\';
        text += c;
    }
    (void)server.command("setblock 0 -60 9 air");
    (void)server.command("setblock 0 -60 9 command_block{auto:1b,Command:\"" + text + "\"}");
    server.tick(2);
    reopen(server);
    const auto state = server.engine->dump();
    for (const auto& [pos, box] : state.overworld().block_entities)
        if (pos == BlockPos{0, -60, 9} && box.program) return (*box.program).success;
    return -1;
}

CIRCUIT_TEST("tag answers, stores and refuses like the official servers") { both("tag"); }
CIRCUIT_TEST("random draws the official sequences of a seed") { both("random"); }
CIRCUIT_TEST("a modifier that can fork the source hides the failures behind it") { both("cond"); }
CIRCUIT_TEST("a condition that nobody passes ends the command in silence") { both("empt"); }
CIRCUIT_TEST("the last of two equal score filters counts") { both("dups"); }
CIRCUIT_TEST("execute on relations and positioned over follow the official servers") { both("rel"); }
CIRCUIT_TEST("execute summon continues as the new entity like the official servers") {
    // Here the rest of a typed command runs one tick after its summon
    // (docs/SERVER.md). The recorded pigs, all in one place, stood still at
    // that moment, and the ids are those of pigs that do too.
    both("xsum", false, "pack", 7);
}
CIRCUIT_TEST("a line of a function sees what earlier lines changed") { both("dep", false, "lines"); }
CIRCUIT_TEST("strict placement keeps, replaces and copies contents like the official server") {
    if (const auto data = content(true)) {
        Server server("java-1.21.8", data);
        replay(server, "strictbe-1.21.8");
        reopen(server);
    }
}
CIRCUIT_TEST("ride mounts, dismounts and refuses like the official servers") { both("ride"); }
CIRCUIT_TEST("damage hurts players and mobs like the official servers") { both("damage"); }
CIRCUIT_TEST("damage gives every damage type its official message") {
    both("dtypes");
    both("dtypes2");
}
CIRCUIT_TEST("damage to players follows the difficulty for the types that scale") {
    // Eight points on both official servers. Zero stands for an immune player.
    struct Trial { const char* type; float peaceful, easy, normal, hard; };
    constexpr const char* levels[]{"peaceful", "easy", "normal", "hard"};
    for (const auto* version : {"java-1.21.4", "java-1.21.8"})
        for (const auto& t : {Trial{"explosion", 0, 5, 8, 12}, Trial{"player_explosion", 0, 5, 8, 12},
                              Trial{"bad_respawn_point", 0, 5, 8, 12}, Trial{"sonic_boom", 0, 5, 8, 12},
                              Trial{"generic", 8, 8, 8, 8}, Trial{"mob_attack", 8, 8, 8, 8}, Trial{"arrow", 8, 8, 8, 8}})
            for (int i = 0; i < 4; ++i) {
                Server server(version);
                (void)server.command("gamerule naturalRegeneration false");
                (void)server.command(std::string("difficulty ") + levels[i]);
                (void)server.command("gamemode survival");
                (void)server.command(std::string("damage @s 8 ") + t.type);
                const auto lost = 20 - server.engine->dump().players.at(0).avatar->living.health;
                require(lost == std::array{t.peaceful, t.easy, t.normal, t.hard}[i], std::string(levels[i]) + " " + t.type + " " + std::to_string(lost));
            }
}
CIRCUIT_TEST("a raised shield stops the damage of a command by its type and place") {
    // Seen on both official servers. The shield faces south.
    struct Trial { const char* wound; int older, newer; }; // wear of the shield, 0 when the player is hurt
    constexpr Trial trials[]{
        {"5 mob_attack at ~ ~ ~4", 6, 6},   {"5 mob_attack at ~ ~ ~-4", 0, 0}, {"5 mob_attack at ~ ~9 ~", 0, 6},
        {"5 mob_attack at ~ ~ ~", 0, 6},    {"5 mob_attack", 0, 0},            {"5 generic at ~ ~ ~4", 0, 0},
        {"5 lava at ~ ~ ~4", 6, 0},         {"5 in_fire at ~ ~ ~4", 6, 0},     {"5 cactus at ~ ~ ~4", 6, 0},
        {"5 sweet_berry_bush at ~ ~ ~4", 6, 0}, {"5 falling_anvil at ~ ~ ~4", 0, 0}, {"5 thrown at ~ ~ ~4", 6, 6},
        {"5 trident at ~ ~ ~4", 6, 6},      {"5 sonic_boom at ~ ~ ~4", 0, 0},  {"100 mob_attack at ~ ~ ~4", 101, 101}};
    for (const bool modern : {false, true})
        for (const auto& t : trials) {
            Server server(modern ? "java-1.21.8" : "java-1.21.4");
            for (const auto* line : {"gamerule naturalRegeneration false", "item replace entity @s weapon.mainhand with shield",
                                     "tp @s 0.5 0 0.5 0 0"}) (void)server.command(line);
            server.tick(3);
            server.network.receive(server.id, server.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
            server.tick(8);
            const auto said = joined(server.command(std::string("damage @s ") + t.wound));
            server.tick(1);
            const auto state = server.engine->dump();
            const auto& user = state.players.at(0);
            const int wear = modern ? t.newer : t.older;
            const auto label = std::string(modern ? "1.21.8 " : "1.21.4 ") + t.wound + ": " + said;
            require((user.avatar->living.health == 20) == (wear != 0), label);
            require(user.slots[hotbar_first].damage == wear, label);
            require(said.contains("commands.damage.invulnerable") == (wear != 0), label);
        }
}
CIRCUIT_TEST("a wound after a blocked one lands in full") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Server server(version);
        for (const auto* line : {"gamerule naturalRegeneration false", "item replace entity @s weapon.mainhand with shield",
                                 "tp @s 0.5 0 0.5 0 0"}) (void)server.command(line);
        server.tick(3);
        server.network.receive(server.id, server.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        server.tick(8);
        (void)server.command("damage @s 5 mob_attack at ~ ~ ~4");
        (void)server.command("damage @s 4 magic");
        require(server.engine->dump().players.at(0).avatar->living.health == 16, "four points on both official servers");
    }
}
CIRCUIT_TEST("a raised shield does not stand in the way of other commands") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Server server(version);
        for (const auto* line : {"item replace entity @s weapon.mainhand with shield", "tp @s 0.5 0 0.5 0 0"}) (void)server.command(line);
        server.tick(3);
        server.network.receive(server.id, server.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        server.tick(8);
        for (const auto& [line, reply] : {std::pair{"give @s stone", "commands.give.success.single"},
                                         {"item replace entity @s hotbar.5 with dirt", "commands.item.entity.set.success.single"},
                                         {"attribute @s max_health get", "commands.attribute.value.get.success"},
                                         {"data get entity @s Health", "commands.data.entity.query"},
                                         {"clear @s stone", "commands.clear.success.single"},
                                         {"damage @s 1 mob_attack at ~ ~ ~4", "commands.damage.invulnerable"}}) {
            const auto said = joined(server.command(line));
            require(said.contains(reply), std::string(line) + ": " + said);
        }
    }
}
CIRCUIT_TEST("a command block leaves a hardcore world hard") {
    for (const bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        Server server(modern ? "java-1.21.8" : "java-1.21.4", data, {}, true);
        (void)server.command("setblock 0 -60 9 command_block{auto:1b,Command:\"difficulty peaceful\"}");
        server.tick(3);
        const auto state = server.engine->dump();
        const auto box = std::ranges::find(state.overworld().block_entities, BlockPos{0, -60, 9}, [](const auto& b) { return b.first; });
        require(box != state.overworld().block_entities.end() && box->second.program, "a command block");
        require((*box->second.program).success == 1 && state.difficulty == 3, "it reports the change, and the world stays hard");
    }
}
CIRCUIT_TEST("a player named by damage gets the rewards of a kill") { both("credit"); }
CIRCUIT_TEST("schedule plans, replaces and clears functions like the official servers") { both("schedule"); }
CIRCUIT_TEST("scheduled functions run at the official ticks") { both("sched2"); }
CIRCUIT_TEST("command blocks and the schedule run functions like the official servers") { both("cbfn"); }
CIRCUIT_TEST("clone copies and refuses like the official servers") { both("clone"); }
CIRCUIT_TEST("clone updates its target like the official servers") { both("clone2"); }
CIRCUIT_TEST("data merge changes a block once and then finds nothing to change like the official servers") { both("merges"); }
CIRCUIT_TEST("setblock and fill take every state, mode and filter like the official servers") { both("blocks", true); }
CIRCUIT_TEST("tp and rotate move entities like the official servers") { both("move"); }
CIRCUIT_TEST("tp moves entities between dimensions like the official servers") { both("tpdim"); }
CIRCUIT_TEST("summon reads the data of an entity like the official servers") { both("sdata"); }
CIRCUIT_TEST("summon and tp admit what the official servers do") { both("adm"); }
CIRCUIT_TEST("tp moves a vehicle and its rider named together like the official servers") { both("party"); }
CIRCUIT_TEST("item replace changes entities like the official servers") { both("irep"); }
CIRCUIT_TEST("fillbiome fills cells and refuses like the official servers") { both("fillbiome"); }
CIRCUIT_TEST("spreadplayers places targets like the official servers") { both("spread"); }
CIRCUIT_TEST("spreadplayers picks the official ground") { both("spread2"); }
CIRCUIT_TEST("enchant adds levels and refuses like the official servers") { both("enchant"); }
CIRCUIT_TEST("entity selectors match and fail like the official servers") { both("selectors", true); }
CIRCUIT_TEST("text components resolve selectors, scores and data") { both("text"); }
CIRCUIT_TEST("SNBT values parse and fail like the official servers") { both("snbt"); }
CIRCUIT_TEST("unusual SNBT literals parse and fail like the official servers") { both("snbt2"); }
CIRCUIT_TEST("commands of earlier releases answer in the official words") { both("replies"); }
CIRCUIT_TEST("scoreboard criteria count like the official servers") { both("criteria"); }
CIRCUIT_TEST("scoreboard, team, trigger and bossbar reply in the official words") { both("score"); }
CIRCUIT_TEST("debug, perf and version answer like the official servers") { both("profile"); }
CIRCUIT_TEST("command blocks keep the official output") { both("output"); }
CIRCUIT_TEST("entity tags survive death, travel and conversion like the official servers") { both("life", false, "pack", 9); }
CIRCUIT_TEST("all dimensions share the random sequences and resets restart them like the official servers") { both("seq2"); }
CIRCUIT_TEST("the schedule of an official level.dat reads and writes back unchanged") {
    for (const auto* version : {"1.21.4", "1.21.8"}) {
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/schedule-level-" + version + ".txt");
        std::string line, hex;
        while (std::getline(file, line)) if (!line.starts_with('#')) hex += line;
        std::vector<std::byte> bytes{std::byte{9}};
        for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
            bytes.push_back(static_cast<std::byte>(std::stoi(hex.substr(i, 2), nullptr, 16)));
        circuit::protocol::Reader in(bytes);
        const auto list = protocol::nbt::read_network(in);
        require(list && !in.remaining() && list->items().size() == 5, "fixture");
        const auto schedule = server::anvil::read_schedule(*list);
        require(schedule && schedule->entries().size() == 5 && schedule->entries()[1].tag && schedule->entries()[1].id == "t:tag" &&
                schedule->entries()[4].id == "t:who", "entries in firing order");
        require(snbt(server::anvil::write_schedule(*schedule)) == snbt(*list), version);
        auto broken = Tag::list(TagType::compound);
        broken.push(Tag::compound());
        require(!server::anvil::read_schedule(broken), "a malformed entry is an error");
    }
}

CIRCUIT_TEST("an editor hears that a command block cannot hold the text") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Server server(version);
        const auto edit = [&](std::size_t count) {
            std::string text;
            while (count-- > 0) text += "\u754c";
            server.network.receive(server.id, server.play("set_command_block").position({0, -60, 3}).string(text, 32767).varint(2).u8(1).take());
            server.tick(2);
            auto lines = server.messages();
            // Opening the editor sends the block's data.
            server.network.receive(server.id, server.play("use_item_on").varint(0).position({0, -60, 3}).varint(1).f32(.5f).f32(1).f32(.5f)
                .boolean(false).boolean(false).varint(1).take());
            server.tick(2);
            (void)server.messages();
            return lines;
        };
        (void)server.command("gamemode creative");
        (void)server.command("setblock 0 -60 3 command_block");
        const auto saved = edit(21845);
        require(saved.size() == 1 && saved[0].contains("advMode.setCommand.success") && saved[0].size() > 65535,
                std::format("the longest text is saved: {} {}", saved.size(), saved.empty() ? "" : saved[0].substr(0, 200)));
        const auto refused = edit(21846);
        require(refused.size() == 1 && refused[0].contains("too long"), "a longer one is refused with a reason");
        require(edit(32767) == refused, "and so is the longest that the packet carries");
        // Quotes double in the reply to a query, past what one string can hold.
        const auto quotes = std::string(32700, '"');
        server.network.receive(server.id, server.play("set_command_block").position({0, -60, 3}).string(quotes, 32767).varint(2).u8(1).take());
        server.tick(2);
        (void)server.messages();
        require(server.command("data get block 0 -60 3 Command").size() == 1, "a long answer arrives or says why not");
    }
}

CIRCUIT_TEST("the sender hears when a schedule limit refuses a command") {
    const auto data = content(true);
    if (!data) return;
    Server server("java-1.21.8", data);
    for (std::size_t i = 0; i < contracts::max_scheduled_functions; ++i) {
        const auto lines = server.command(std::format("schedule function t:say {}t append", 1000000 + i));
        require(lines.size() == 1 && lines[0].contains("commands.schedule.created.function"), "within the limit");
    }
    const auto refused = server.command("schedule function t:say 9000000t append");
    require(refused.size() == 1 && refused[0].contains("red"), "one past the limit is refused aloud");
    const auto cleared = server.command("schedule clear t:say");
    require(cleared.size() == 1 && cleared[0].contains("4096"), "nothing was dropped");
}

// A walking client sends a position every tick, before its command.
CIRCUIT_TEST("a walking player's commands reach entities, in the order typed") {
    for (const bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        Server server(modern ? "java-1.21.8" : "java-1.21.4", data);
        (void)server.command("tp @s 0.5 -60 0.5");
        for (const int x : {3, 5}) (void)server.command(std::format("summon pig {} -60 3 {{NoAI:1b,NoGravity:1b,PersistenceRequired:1b}}", x));
        const auto send = [&](std::string_view text) {
            server.network.receive(server.id, server.play("chat_command").string(text, 32767).take());
        };
        double x = .5;
        const auto walk = [&] { server.network.receive(server.id, server.play("move_player_pos").f64(x += .1).f64(-60).f64(.5).u8(1).take()); };
        walk();
        send("tag @e[type=pig] add walked");
        send("tag @e[type=pig,limit=1,sort=nearest] remove walked");
        send("time set 77");
        walk();
        for (int i = 0; i < 6; ++i) server.tick(), walk();
        const auto lines = server.messages();
        require(lines.size() == 3 && lines[0].contains("commands.tag.add.success.multiple") &&
                    lines[1].contains("commands.tag.remove.success.single") && lines[2].contains("commands.time.set"),
                "each command answers in its turn: " + (lines.empty() ? std::string("nothing") : lines[0]));
    }
}

void remember(Server& server, std::string_view list, std::size_t count) {
    (void)server.command("data modify storage t:t s set value \"" + std::string(30000, 'x') + "\"");
    (void)server.command(std::format("data modify storage t:t {} set value []", list));
    for (std::size_t i = 0; i < count; ++i) (void)server.command(std::format("data modify storage t:t {} append from storage t:t s", list));
}

CIRCUIT_TEST("texts too long for a packet never end the tick") {
    on_both([](Server& server, bool) {
        remember(server, "m", 3);
        for (const auto* form : {"title @a title ", "title @a subtitle ", "title @a actionbar ", "tellraw @a "}) {
            const auto command = std::string(form) + R"({"nbt":"m[]","storage":"t:t"})";
            require(in_block(server, command) == 1, command);
            (void)server.command(command);
        }
        // The text fits a command, but not the 65,535 bytes of a string.
        std::string wide = "\"";
        for (int i = 0; i < 22000; ++i) wide += "\u6f22";
        wide += "\"";
        for (const auto* form : {"title @a title ", "tellraw @a ", "bossbar add t:wide ", "bossbar set t:wide name ", "team add wide ",
                                 "team modify wide prefix ", "scoreboard objectives add wide dummy ",
                                 "scoreboard objectives modify wide displayname ", "say ", "msg @a "}) {
            (void)server.command(form + wide);
            (void)in_block(server, form + wide);
        }
        require(!server.command("time query daytime").empty(), "the player is still connected");
    });
}

CIRCUIT_TEST("execute summon gives up in a frozen world and lets the player go on") {
    on_both([](Server& server, bool) {
        server.network.receive(server.id, server.play("chat_command").string("execute summon pig run tag @s add late", 32767).take());
        const auto turn = [&] {
            server.sessions.process(server.network, server.out, *server.engine);
            server.out.flush();
            for (auto& [_, client] : server.clients) server.receive(client);
        };
        turn();
        server.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, server.out);
        for (int i = 0; i < 25; ++i) turn();
        require(joined(server.messages()).contains("commands.summon.failed"), "a visible failure");
        server.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, server.out);
        server.tick(2);
        require(!server.command("time query daytime").empty(), "the next command is answered");
    });
}

CIRCUIT_TEST("a command block keeps no output that a checkpoint refuses") {
    // A function tag whose reply names more than 262,144 bytes of functions.
    struct Pack {
        std::filesystem::path root = std::filesystem::temp_directory_path() / std::format("circuit-names-{}", ::getpid());
        ~Pack() { std::filesystem::remove_all(root); }
    } pack;
    const auto functions = pack.root / "data/long/function", tags = pack.root / "data/long/tags/function";
    std::filesystem::create_directories(functions);
    std::filesystem::create_directories(tags);
    std::string all;
    for (int i = 0; i < 1200; ++i) {
        const auto name = std::format("{:04}{}", i, std::string(230, 'x'));
        std::ofstream(functions / (name + ".mcfunction")) << "# nothing\n";
        all += std::string(i ? "," : "") + "\"long:" + name + "\"";
    }
    std::ofstream(tags / "all.json") << "{\"values\":[" << all << "]}";
    for (const bool modern : {false, true}) {
        const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto* game = modern ? "java-1.21.8" : "java-1.21.4";
        std::ofstream(pack.root / "pack.mcmeta") << std::format(R"({{"pack":{{"pack_format":{},"description":"long names"}}}})", modern ? 81 : 61);
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        Server server(game, std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {pack.root.string()}}).value()));
        (void)in_block(server, "function #long:all");
        const auto state = server.engine->dump();
        for (const auto& [pos, box] : state.overworld().block_entities)
            if (box.program) require(!(*box.program).output.empty(), "a shorter text replaces it");
    }
}

CIRCUIT_TEST("a function that removes its own source can still turn it") {
    struct Pack {
        std::filesystem::path root = std::filesystem::temp_directory_path() / std::format("circuit-turn-{}", ::getpid());
        ~Pack() { std::filesystem::remove_all(root); }
    } pack;
    const auto functions = pack.root / "data/turn/function";
    std::filesystem::create_directories(functions);
    std::ofstream(functions / "gone.mcfunction") << "kill @s\nrotate @s facing 0 0 0\nsetblock 4 -58 9 stone\n";
    for (const bool modern : {false, true}) {
        const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto* game = modern ? "java-1.21.8" : "java-1.21.4";
        std::ofstream(pack.root / "pack.mcmeta") << std::format(R"({{"pack":{{"pack_format":{},"description":"turn"}}}})", modern ? 81 : 61);
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        Server server(game, std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {pack.root.string()}}).value()));
        (void)server.command("summon item 4 -60 9 {Item:{id:\"minecraft:stone\",count:1}}");
        (void)in_block(server, "execute as @e[type=item] run function turn:gone");
        require(server.engine->block(DimensionId::overworld, {4, -58, 9}).value().is(BlockType::stone), "the line behind the turn runs");
        const auto state = server.engine->dump();
        require(std::ranges::none_of(state.overworld().entities, [](const auto& e) { return e.kind == EntityKind::item; }), "the item is gone");
    }
}

CIRCUIT_TEST("a blank writable book loaded on a lectern keeps page -1 across a checkpoint") {
    for (const bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        Server server(modern ? "java-1.21.8" : "java-1.21.4", data);
        (void)server.command(R"(setblock 0 -60 2 lectern[has_book=true]{Book:{id:"minecraft:writable_book",count:1}})");
        const auto cell = server.engine->block_entity(DimensionId::overworld, {0, -60, 2});
        require(cell && *cell && (**cell).cook_time == -1, "no pages in the loaded book");
        reopen(server, 1);
    }
}

CIRCUIT_TEST("a gateway placed by command keeps its exit, its precision and its age") {
    for (const bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        Server server(modern ? "java-1.21.8" : "java-1.21.4", data);
        (void)server.command("setblock 0 -60 2 end_gateway{exit_portal:[I;300,80,-4],ExactTeleport:1b,Age:300L}");
        const auto cell = server.engine->block_entity(DimensionId::overworld, {0, -60, 2});
        require(cell && *cell && (**cell).gateway, "a gateway");
        const auto& gate = *(**cell).gateway;
        require(gate.exit == BlockPos{300, 80, -4} && gate.exact && gate.age >= 300 && gate.age < 310, "with what the command says");
        reopen(server, 1);
    }
}

CIRCUIT_TEST("strict placement creates the block entity of every block that has one") {
    constexpr std::array names{
        "chest", "trapped_chest", "hopper", "oak_sign", "oak_wall_sign", "oak_hanging_sign", "campfire", "soul_campfire", "jukebox", "furnace",
        "barrel", "shulker_box", "brewing_stand", "dispenser", "dropper", "lectern", "beehive", "spawner", "command_block", "beacon",
        "ender_chest", "bell", "decorated_pot", "comparator", "crafter", "conduit", "suspicious_sand", "creaking_heart", "sculk_catalyst",
        "sculk_sensor", "sculk_shrieker", "trial_spawner", "vault", "end_gateway", "moving_piston"};
    const auto data = content(true);
    if (!data) return;
    Server server("java-1.21.8", data);
    const auto boxes = [&](int z) {
        std::map<int, BlockEntity> out;
        const auto state = server.engine->dump();
        for (auto [pos, box] : state.overworld().block_entities)
            if (pos.z == z) {
                box.order = {};
                out.emplace(pos.x, std::move(box));
            }
        return out;
    };
    for (std::size_t i = 0; i < names.size(); ++i) {
        (void)server.command(std::format("setblock {} -60 2 {}", 2 * i - 32, names[i]));
        (void)server.command(std::format("setblock {} -60 5 {} strict", 2 * i - 32, names[i]));
    }
    (void)server.command("clone -32 -60 2 37 -60 2 -32 -60 8 strict");
    const auto usual = boxes(2);
    for (const int z : {5, 8}) {
        const auto own = boxes(z);
        std::string differs;
        for (std::size_t i = 0; i < names.size(); ++i) {
            const auto x = static_cast<int>(2 * i) - 32;
            if (own.contains(x) != usual.contains(x)) differs += std::string(" ") + names[i];
        }
        require(differs.empty(), std::format("row {}:{}", z, differs));
    }
    reopen(server);
    server.tick(40);
    reopen(server);
    // One block after another over the same places.
    for (const auto* name : {"barrel", "campfire", "oak_sign", "jukebox", "stone"}) {
        (void)server.command(std::format("fill -32 -60 5 37 -60 5 {} strict", name));
        const auto count = boxes(5).size();
        require(count == (std::string_view(name) == "stone" ? 0u : 70u), std::format("{} block entities of {}", count, name));
        reopen(server);
        server.tick(3);
    }
}

CIRCUIT_TEST("nested operations of a stored value have a depth limit") {
    on_both([](Server& server, bool modern) {
        if (!modern) return;
        const auto nested = [&](std::string_view name, int depth) {
            std::string text;
            for (int i = 0; i < depth; ++i) text += name;
            return joined(server.command("data modify storage t:t x set value " + text + "1" + std::string(std::min(depth, 2000), ')')));
        };
        require(nested("a(", 3).contains("snbt.parser.no_such_operation"), "shallow");
        require(nested("bool(", 500).contains("commands.data.storage.modified"), "deep");
        require(nested("bool(", 600).contains("arguments.nbtpath.too_deep"), "too deep");
        require(nested("a(", 15000).contains("arguments.nbtpath.too_deep"), "far too deep");
        require(nested("[a(", 9000).contains("arguments.nbtpath.too_deep"), "mixed");
    });
}

CIRCUIT_TEST("the dynamic parts of one text share a budget") {
    const auto& tables = *protocol::ContentTables::for_protocol(769);
    // Each value names ten values of the next level.
    const auto level = [](std::size_t n) {
        return std::format(R"({{"nbt":"v","storage":"t:{}","interpret":true,"separator":""}})", n);
    };
    const auto text = server::text::read(auth::Json::parse(level(0)).value(), tables);
    require(text.has_value(), "a readable text");
    std::size_t reads{};
    const auto source = [&](std::size_t levels) {
        server::text::Source out;
        out.values = [&, levels](std::string_view, std::string_view where, std::string_view) -> std::optional<std::vector<protocol::nbt::Tag>> {
            require(++reads < 20000, "endless reading");
            const auto n = std::stoul(std::string(where.substr(2))) + 1;
            return std::vector(10, protocol::nbt::Tag::string(n < levels ? level(n) : "x"));
        };
        return out;
    };
    require(server::text::resolve(*text, source(2), tables).has_value(), "a hundred parts");
    reads = 0;
    require(!server::text::resolve(*text, source(12), tables) && reads < 1000, "a million million parts");
    // The receivers of a personal text share it as well.
    const auto shared = source(2);
    int seen{};
    for (int i = 0; i < 1000; ++i) {
        const auto own = shared;
        seen += server::text::resolve(*text, own, tables).has_value();
    }
    require(seen > 20 && seen < 200, std::format("{} receivers", seen));
}
} // namespace
} // namespace circuit::test::exchange

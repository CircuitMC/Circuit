// SPDX-License-Identifier: AGPL-3.0-only
#include "command_machine.hpp"
#include "../../src/view/storage_command.hpp"
#include "../../src/server/wire.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::machine;
constexpr PlayerKey bob{31, 3}, carol{31, 4};
constexpr BlockPos cell{8, 65, 8};

void players(Machine& m) {
    m.step({BindPlayerName{alice, "Alice"}, PlayerPresence{bob, {10.5, 64., 8.5}}, BindPlayerName{bob, "Bob"},
            PlayerPresence{carol, {12.5, 64., 8.5}}, BindPlayerName{carol, "Carol"},
            ScoreMutation{ScoreMutation::Create{"out", {}}}});
}

CommandMemory impulse(Machine& m, std::string_view command) {
    const auto text = std::format(R"(setblock 8 65 8 command_block{{auto:1b,Command:"{}"}})", command);
    CommandQueue queue;
    require(host::enqueue_placement(host::command_words(text), {}, m.bundle, queue), "command block placement");
    m.step({std::move(queue.drain().front().body)});
    const auto box = m.strict->block_entity(DimensionId::overworld, cell);
    require(box && *box && (**box).program, "the impulse keeps its command");
    return *(**box).program;
}

int result(const WorldDump& state) {
    const auto board = Scoreboard::restore(state.scores.image()).value();
    return board.get({"value", "out"}).value_or(-1);
}

bool contains(const std::vector<std::byte>& packet, std::string_view word) {
    return std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()).contains(word);
}

CIRCUIT_TEST("program commands send teammsg and tm only to the executing player's team") {
    Pack pack;
    pack.add("chat", "team add amber\nteam join amber Alice\nteam join amber Bob\n"
                     "execute as Bob store result score value out run teammsg near @p");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        const auto state = m.step({m.run("function p:chat")});
        require(result(state) == 2, "count online team members including the sender");
        const auto check = [&](PlayerKey from, PlayerKey to) {
            const auto& sent = m.strict->block_effects().messages;
            const auto matches = [&](PlayerKey player, std::string_view key) {
                return std::ranges::count_if(sent, [&](const auto& msg) {
                    return msg.audience == std::vector{player} && contains(msg.minimal, key) &&
                           contains(msg.packet, "amber") && contains(msg.packet, "near ");
                });
            };
            require(matches(from, "chat.type.team.sent") == 1 && matches(to, "chat.type.team.text") == 1 &&
                    std::ranges::count_if(sent, [](const auto& msg) { return !msg.minimal.empty(); }) == 2,
                    "one outgoing echo, one teammate, no public chat");
        };
        check(bob, alice);
        require(impulse(m, "execute as @a[name=Alice] run tm near @p").success == 1, "one successful invocation");
        check(alice, bob);
        m.step({place(cell, blocks::air())});
        require(!impulse(m, "tm near @p").success && m.strict->block_effects().messages.empty(),
                "a block without an executor has no team");
    }
}

CIRCUIT_TEST("program commands stop sounds with the active audience, filters and version") {
    Pack pack;
    pack.add("stop", "execute as Bob store success score value out run stopsound @s * lab:bell");
    pack.add("ui", "stopsound @a ui");
    pack.add("bad", "stopsound @a *");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        const host::Wire wire(m.bundle.protocol);
        require(m.data.functions.size() == (m.bundle.protocol == 772 ? 2u : 1u), "ui is new and * needs an id");
        const auto state = m.step({m.run("function p:stop")});
        require(result(state) == 1, "a selected listener");
        const auto& sent = m.strict->block_effects().messages;
        require(std::ranges::any_of(sent, [&](const auto& message) {
            return message.audience == std::vector{bob} && message.packet == wire.stop_sound({}, "lab:bell");
        }), "the function stops only Bob's bell");
        require(impulse(m, "stopsound @a music").success == 1, "one successful command, three receivers");
        const auto& messages = m.strict->block_effects().messages;
        require(messages.size() == 2 && messages.front().audience.size() == 3 &&
                messages.front().packet == wire.stop_sound(1) && messages.back().operators &&
                contains(messages.back().packet, "commands.stopsound.success.source.any"), "command output and filter");
    }
}

CIRCUIT_TEST("program commands resolve particle coordinates and range from the active frame") {
    Pack pack;
    pack.add("spark", "execute positioned 42.5 64.5 8.5 store success score value out run particle flame ~ ~ ~ 0 0 0 0 4 normal @a");
    pack.add("bad", "particle dust");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        require(m.data.functions.size() == 1, "parameterized particles remain unavailable");
        const host::Wire wire(m.bundle.protocol);
        const auto state = m.step({m.run("function p:spark")});
        const auto& sent = m.strict->block_effects().messages;
        require(result(state) == 1 && std::ranges::any_of(sent, [&](const auto& msg) {
            return msg.audience == std::vector{carol} &&
                   msg.packet == wire.simple_particle("minecraft:flame", {42.5, 64.5, 8.5}, {}, 0, 4, false);
        }), "Bob is exactly 32 blocks away");
        require(impulse(m, "particle flame ~ ~1 ~ 0 0 0 0 1 force @p").success == 1, "one selected observer");
        const auto& first = m.strict->block_effects().messages.front();
        require(first.audience == std::vector{alice} &&
                first.packet == wire.simple_particle("minecraft:flame", {8.5, 66.5, 8.5}, {}, 0, 1, true),
                "one block above the impulse's center");
        m.step({place(cell, blocks::air())});
        require(!impulse(m, "particle flame 200 64 0").success, "no normal delivery outside the radius");
    }
}

CIRCUIT_TEST("program commands play sounds at the source and project a minimum to distant listeners") {
    Pack pack;
    pack.add("listeners", "team add amber\nteam join amber Bob\nteam modify amber color gold");
    pack.add("bell", "execute as Bob positioned 42.5 64 8.5 store success score value out run playsound bell master @s ~ ~ ~ 1 1 0.25");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        const host::Wire wire(m.bundle.protocol);
        m.step({m.run("function p:listeners")});
        const auto state = m.step({m.run("function p:bell")});
        const auto& sent = m.strict->block_effects().messages;
        auto expected = wire.play_named_sound("minecraft:bell", 0, {12.5, 64., 8.5}, .25f, 1, 0);
        expected.resize(expected.size() - 8); // only the seed varies
        require(result(state) == 1 && std::ranges::any_of(sent, [&](const auto& msg) {
            return msg.audience == std::vector{bob} && msg.packet.size() >= expected.size() &&
                   std::ranges::equal(msg.packet | std::views::take(expected.size()), expected);
        }), "minimum volume two blocks toward the source");
        require(impulse(m, "playsound bell music Bob").success, "one decorated listener");
        const auto& single = m.strict->block_effects().messages;
        require(single.size() == 2 && contains(single.back().packet, "commands.playsound.success.single") &&
                contains(single.back().packet, "Bob") && contains(single.back().packet, "gold"),
                "the operator sees the listener's team color");
        m.step({place(cell, blocks::air())});
        require(!impulse(m, "playsound bell").success, "a stationary block has no default player");
        m.step({place(cell, blocks::air())});
        require(impulse(m, "playsound bell music @a").success == 1, "one invocation");
        const auto& sounds = m.strict->block_effects().messages;
        require(sounds.size() == 2 && sounds.front().audience.size() == 3 &&
                contains(sounds.back().packet, "commands.playsound.success.multiple"), "shared sound and operator reply");
    }
}

CIRCUIT_TEST("program commands stage bossbar changes, visible reads and ordered membership") {
    Pack pack;
    pack.add("bars", "bossbar add p:level \"Level\"\nbossbar set p:level value 17\n"
                     "execute as Bob run bossbar set p:level players @s\n"
                     "return run bossbar get p:level value");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        const auto state = m.step({m.run("execute store result score value out run function p:bars")});
        const auto entries = state.bossbars.image().entries;
        require(result(state) == 17 && entries.size() == 1 && entries.front().second.value == 17 &&
                entries.front().second.players == std::vector{bob}, "read after three changes, resolved from the frame");
        require(m.strict->boss_updates().size() == 3 &&
                std::ranges::equal(m.strict->boss_updates(), m.oracle->boss_updates()), "same ordered boss bar receipts");
        m.kept("boss bars changed by a function");
        require(!impulse(m, "bossbar set p:level value 17").success && m.strict->boss_updates().empty(),
                "unchanged value fails without writing");
        m.step({place(cell, blocks::air())});
        require(impulse(m, "bossbar set p:level players @a[distance=..2]").success == 1 &&
                m.strict->dump().bossbars.image().entries.front().second.players == std::vector{alice},
                "distance from the command block");
        m.step({place(cell, blocks::air())});
        require(impulse(m, "bossbar remove p:level").success == 1 && m.strict->dump().bossbars.empty(),
                "removing the last bar clears the snapshot");
    }
}

CIRCUIT_TEST("program commands query a settled player attribute in the selected frame") {
    Pack pack;
    pack.add("value", "execute as Bob store success score value out run attribute @s movement_speed base get 10");
    pack.add("unknown", "attribute @s nonexistent get");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        require(m.data.functions.size() == 1, "unknown attribute rejected at load");
        require(result(m.step({m.run("function p:value")})) == 1, "the function finds Bob");
        const auto query = impulse(m, "attribute @p movement_speed get");
        require(query.success == 1 && !query.output.empty() && m.strict->block_effects().messages.empty(),
                "private query has a stored reply");
        m.step({place(cell, blocks::air())});
        require(!impulse(m, "attribute @p movement_speed modifier value get p:absent").success,
                "missing modifier fails");
    }
}

CIRCUIT_TEST("a function writes attributes and reads the scaled number of what it wrote") {
    Pack pack;
    pack.add("write", "execute as Bob run attribute @s scale base set 2.5\n"
                      "execute as Bob run attribute @s scale modifier add p:x 1.25 add_value\n"
                      "execute as Bob store result score value out run attribute @s scale get 10");
    pack.add("again", "execute as Bob store result score value out run attribute @s scale modifier add p:x 1 add_value");
    pack.add("undo", "execute as Bob store result score value out run attribute @s scale modifier value get p:x -100");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        require(result(m.step({m.run("function p:write")})) == 37, "toward zero");
        require(result(m.step({m.run("function p:again")})) == 0, "already there");
        require(result(m.step({m.run("function p:undo")})) == -125, "of one modifier");
        require(impulse(m, "attribute @p[name=Bob] scale base reset").success == 1, "a command block writes, too");
        m.kept("attributes changed by functions");
    }
}

CIRCUIT_TEST("program commands keep the seed private and return the world's low word") {
    Pack pack;
    pack.add("seed", "return run seed");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        const auto state = m.step({m.run("execute store result score value out run function p:seed")});
        require(result(state) == 0, "the zero seed is a successful result");
        const auto block = impulse(m, "seed");
        require(block.success == 1 && !block.output.empty() && m.strict->block_effects().messages.empty(),
                "the seed is retained by the block without an operator echo");
    }
}

CIRCUIT_TEST("program commands read help from the command tree of their permission level") {
    Pack pack;
    pack.add("usage", "execute store success score value out run help weather");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        require(result(m.step({m.run("function p:usage")})) == 1, "weather is visible to a function");
        const auto usage = impulse(m, "help time query");
        require(usage.success == 1 && !usage.output.empty() && m.strict->block_effects().messages.empty(),
                "a private usage line in the command memory");
        m.step({place(cell, blocks::air())});
        require(!impulse(m, "help ban").success, "no help for administrator commands");
    }
}

CIRCUIT_TEST("program commands expose version only on 1.21.8 and keep its replies private") {
    Pack pack;
    pack.add("version", "execute store success score value out run version");
    for (const auto version : versions) {
        Machine m(version, pack);
        const bool modern = m.bundle.protocol == 772;
        require(m.data.functions.size() == std::size_t(modern), "version-specific command tree");
        players(m);
        if (modern) require(result(m.step({m.run("function p:version")})) == 1, "one successful version command");
        const auto block = impulse(m, "version");
        require(block.success == int(modern) && m.strict->block_effects().messages.empty(), "private release data");
    }
}
CIRCUIT_TEST("program commands count the live roster for a silent list query") {
    Pack pack;
    pack.add("count", "return run list uuids");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        require(result(m.step({m.run("execute store result score value out run function p:count")})) == 3,
                "the function counts all connected players");
        require(impulse(m, "execute store result score value out run function p:count").success == 1 &&
                result(m.strict->dump()) == 3, "the block gets a return value without a directory packet");
    }
}
CIRCUIT_TEST("program commands change permanent chunk marks and query their own changes") {
    Pack pack;
    pack.add("mark", "execute positioned -1 64 0 run forceload add ~ ~ ~16 ~\n"
                     "execute store success score value out run forceload query -1 0");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        const auto state = m.step({m.run("function p:mark")});
        const auto permanent = [](const auto& t) {
            return t.type == TicketType::forced && !t.radius && !t.expires && t.level == 31;
        };
        require(result(state) == 1 && std::ranges::count_if(state.tickets, permanent) == 2, "both sides of zero");
        m.kept("permanent marks survive a checkpoint");
        require(!impulse(m, "forceload add ~ ~").success, "an already marked column fails");
        const auto& marks = m.strict->block_effects().forced;
        require(marks && marks->save.front() == (m.bundle.protocol == 769 ? std::optional(false) : std::nullopt),
                "only 1.21.4 changes the save decision for a duplicate");
        m.step({place(cell, blocks::air())});
        require(!impulse(m, "forceload add 0 0 4096 0").success, "257 columns are too many");
        m.step({place(cell, blocks::air())});
        require(impulse(m, "forceload remove all").success == 1 &&
                std::ranges::none_of(m.strict->dump().tickets, permanent), "clear only the permanent marks");
        m.kept("removal survives a restart");
    }
}

CIRCUIT_TEST("program commands get entity UUID words and keep private block and storage answers") {
    Pack pack;
    pack.add("word", "execute store result score value out run data get entity @n[type=minecart] UUID[-1]");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        m.step({m.run("summon minecart 8 68 8 {UUID:[I;1,2,3,-7]}")});
        require(result(m.step({m.run("function p:word")})) == -7, "the signed low word is preserved");
        const auto check = [&](std::string_view command) {
            const auto memory = impulse(m, command);
            require(memory.success == 1 && !memory.output.empty() && m.strict->block_effects().messages.empty(), command);
            m.step({place(cell, blocks::air())});
        };
        check("data get entity @n[type=minecart] Motion[0]");
        check("data get entity @p UUID");
        check("data get block ~ ~ ~ Command");
        m.step({m.run("data merge storage p:sample {count:3}")});
        check("data get storage p:sample count");
        const auto scaled = impulse(m, "execute store result score value out run data get storage p:sample count 2");
        require(scaled.success && !scaled.output.empty() && result(m.strict->dump()) == 6, "scaled read and stored value");
    }
}

CIRCUIT_TEST("program commands merge storage and reject a lossy compound block change") {
    Pack pack;
    pack.add("merge", "data merge storage p:test {nested:{a:2}}\ndata merge storage p:test {nested:{b:3}}\n"
                      "execute store result score value out run data get storage p:test nested");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        require(result(m.step({m.run("function p:merge")})) == 2, "merge keeps both keys");
        m.step({m.run("setblock 9 65 8 command_block{Command:'say old'}")});
        require(!impulse(m, "data merge block 9 65 8 {Command:'say changed',extra:1}").success,
                "no partial merge");
        const auto box = m.strict->block_entity(DimensionId::overworld, {9, 65, 8});
        require(box && *box && (**box).program && (**box).program->command == "say old", "no change");
        m.step({place(cell, blocks::air())});
        require(impulse(m, "data merge block 9 65 8 {Command:'say changed'}").success &&
                !m.strict->block_effects().messages.empty(), "operator feedback for a supported edit");
        m.kept("merged command and storage");
    }
}

circuit::protocol::nbt::Tag document(const WorldDump& state) {
    circuit::view::StorageView values;
    require(values.restore(state.command_storage.image()).has_value(), "read committed storage");
    return values.read("p:test").value();
}

CIRCUIT_TEST("program commands modify storage from entity UUID arrays without widening signed words") {
    using circuit::protocol::nbt::Tag;
    Pack pack;
    pack.add("copy", "data modify storage p:test id set from entity @e[tag=source,limit=1] UUID\n"
                     "data modify storage p:test word set from entity @n[type=minecart] UUID[-1]\n"
                     "data modify storage p:test user set from entity @s UUID");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        m.step({m.run("summon minecart 8 68 8 {Tags:[source],UUID:[I;1,-2,3,-4]}")});
        const auto value = document(m.step({m.run("function p:copy")}));
        const auto* id = value.find("id");
        require(id && *id == Tag::int_array({1, -2, 3, -4}) && value.find("word") &&
                *value.find("word") == Tag::int_(-4) && value.find("user") &&
                *value.find("user") == Tag::int_array({0, 62, 0, 11}), "copied UUIDs and a scalar word");
        require(impulse(m, "data modify storage p:test again set from entity @n[type=minecart] UUID").success, "copy succeeds");
        const auto copied = document(m.strict->dump());
        require(copied.find("again") && *copied.find("again") == *id, "same typed array copied from a command block");
        m.kept("copied UUID arrays");
    }
}

CIRCUIT_TEST("program commands read machine fields from the physical block entity") {
    Pack pack;
    pack.add("read", "execute store result score value out run data get block 9 65 8 BrewTime");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        m.step({m.run("setblock 9 65 8 brewing_stand")});
        require(result(m.step({m.run("function p:read")})) == 0, "a new brewing stand is idle");
        for (const auto& [block, field] : {std::pair{"smoker", "cooking_time_spent"}, {"blast_furnace", "lit_total_time"},
                                           {"furnace", "RecipesUsed"}, {"crafter", "disabled_slots"}}) {
            m.step({m.run(std::format("setblock 9 65 8 {}", block))});
            require(impulse(m, std::format("data get block 9 65 8 {}", field)).success, field);
            m.step({place(cell, blocks::air())});
        }
    }
}

CIRCUIT_TEST("program commands remove filtered storage members and reset command memory fields") {
    using circuit::protocol::nbt::Tag;
    Pack pack;
    pack.add("remove", "data merge storage p:test {a:[{n:1},{n:2},{n:1}],words:[I;3,2,1]}\n"
                       "execute store result score value out run data remove storage p:test a[{n:1}]\n"
                       "data remove storage p:test words[-1]");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        auto state = m.step({m.run("function p:remove")});
        const auto root = document(state);
        require(result(state) == 2 && root.find("a") && root.find("a")->items().size() == 1 &&
                root.find("words") && *root.find("words") == Tag::int_array({3, 2}), "two matches and one signed index");
        m.step({m.run("setblock 9 65 8 command_block{Command:'say old',SuccessCount:6}")});
        require(impulse(m, "data remove block 9 65 8 Command").success, "remove an editable key");
        const auto box = m.strict->block_entity(DimensionId::overworld, {9, 65, 8});
        require(box && *box && (**box).program && (**box).program->command.empty() && (**box).program->success == 6,
                "the independent success count survives");
        m.step({place(cell, blocks::air())});
        require(!impulse(m, "data remove block 9 65 8 id").success, "the block identity cannot be removed");
        m.kept("filtered removals");
    }
}

CIRCUIT_TEST("program commands preserve setblock hive occupants and never capture a stripped placement") {
    Pack pack;
    const std::string data = R"({bees:[{ticks_in_hive:5,min_ticks_in_hive:600,entity_data:{id:'minecraft:bee',Age:-20}}]})";
    pack.add("nest", "setblock 9 65 8 bee_nest" + data);
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        m.step({m.run("function p:nest")});
        const auto check = [&](BlockPos pos) {
            const auto box = m.strict->block_entity(DimensionId::overworld, pos);
            require(box && *box && (**box).hive && (**box).hive->bees.size() == 1, "the bee stays in the block");
            const auto& bee = (**box).hive->bees.front();
            require(bee.age == -20 && bee.ticks >= 5 && bee.minimum == 600, "age and both hive timers survive");
        };
        check({9, 65, 8});
        require(impulse(m, "setblock 10 65 8 beehive" + data).success, "a block places a filled hive");
        check({10, 65, 8});
        m.step({m.run("setblock 11 65 8 beehive" + data)});
        check({11, 65, 8});
        const auto state = m.step({m.run("execute store result score value out run setblock 12 65 8 beehive" + data)});
        const auto target = m.strict->block_entity(DimensionId::overworld, {12, 65, 8});
        require(target && !*target && result(state) != 1, "no empty hive or success for an unsupported receipt");
        m.step({m.run("setblock 13 65 8 beehive{bees:[{ticks_in_hive:1,min_ticks_in_hive:20},"
                      "{ticks_in_hive:2,min_ticks_in_hive:30,entity_data:{Age:-15}},"
                      "{ticks_in_hive:3,min_ticks_in_hive:40,entity_data:{id:bee}}]}")});
        const auto sparse = m.strict->block_entity(DimensionId::overworld, {13, 65, 8});
        require(sparse && *sparse && (**sparse).hive && (**sparse).hive->bees.size() == 3 &&
                (**sparse).hive->bees[1].age == -15 && (**sparse).hive->bees[2].minimum == 40,
                "optional entity records stay in timer order");
        m.kept("placed hive occupants");
    }
}

CIRCUIT_TEST("program commands replace brewing stand slots and update the bottle display") {
    Pack pack;
    pack.add("brew", "item replace block 9 65 8 container.0 with glass_bottle\n"
                     "item replace block 9 65 8 container.3 with sugar\n"
                     "execute store result score value out run data get block 9 65 8 Items");
    const BlockPos stand{9, 65, 8};
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        m.step({m.run("setblock 9 65 8 brewing_stand")});
        require(result(m.step({m.run("function p:brew")})) == 2, "both physical slots are readable");
        const auto check = [&](bool bottle) {
            const auto box = m.strict->block_entity(DimensionId::overworld, stand);
            require(box && *box && (**box).slots.size() == 5 && (**box).slots[0].empty() != bottle &&
                    !(**box).slots[3].empty(), "the ingredient is independent of the bottle");
            require(m.strict->block(DimensionId::overworld, stand).value() == blocks::brewing_stand(bottle ? 1 : 0),
                    "the stand shows the occupied slot");
        };
        check(true);
        m.kept("brewing stand with bottle and ingredient");
        require(impulse(m, "item replace block 9 65 8 container.0 with air").success, "empty the first slot");
        check(false);
        m.step({place(cell, blocks::air())});
        require(!impulse(m, "item replace block 9 65 8 container.5 with sugar").success, "no sixth slot");
        check(false);
    }
}

CIRCUIT_TEST("program commands retain summon Thrower and NoAI without inventing projectile equipment") {
    using circuit::protocol::nbt::Tag;
    Pack pack;
    pack.add("spawn", "summon item 10 70 10 {Item:{id:diamond},Thrower:[I;1,-2,3,-4]}\n"
                      "summon cow 8 70 8 {NoAI:1b}\n"
                      "data modify storage p:test from set from entity @n[type=item] Thrower\n"
                      "data modify storage p:test ai set from entity @n[type=cow] NoAI");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        const auto state = m.step({m.run("function p:spawn")});
        const auto root = document(state);
        require(root.find("from") && *root.find("from") == Tag::int_array({1, -2, 3, -4}), "an independent item thrower");
        require(root.find("ai") && *root.find("ai") == Tag::boolean(true), "a cow with AI disabled");
        const auto& actors = state.level(DimensionId::overworld).entities;
        const auto cow = std::ranges::find(actors, EntityKind::cow, &Entity::kind);
        require(cow != actors.end() && cow->animal().timers.no_ai && !cow->animal().no_gravity, "gravity remains enabled");
        m.kept("a disabled cow and an item thrower");
        require(!impulse(m, "summon arrow 10 70 10 {Owner:[I;1,2,3,4],pickup:0b}").success,
                "the saved form cannot retain a weaponless owner");
        const auto after = m.strict->dump();
        require(std::ranges::none_of(after.level(DimensionId::overworld).entities,
            [](const auto& actor) { return actor.kind == EntityKind::arrow; }), "no synthetic weapon or ownerless arrow");
    }
}

CIRCUIT_TEST("program commands keep a known arrow owner with its recorded launch weapon") {
    using circuit::protocol::nbt::Tag;
    Pack pack;
    pack.add("owner", "data modify storage p:test archer set from entity @n[type=arrow] Owner");
    for (const auto version : versions) {
        Machine m(version, pack);
        players(m);
        require(!impulse(m, "summon arrow 10 80 10 {Owner:[I;0,31,0,3],pickup:1b}").success,
                "even a connected owner needs a weapon");
        m.step({place(cell, blocks::air())});
        require(impulse(m, "summon arrow 10 80 10 {Owner:[I;0,31,0,3],pickup:1b,weapon:{id:'minecraft:bow',count:1}}").success,
                "a player shot with its bow");
        const auto state = m.step({m.run("function p:owner")});
        const auto root = document(state);
        require(root.find("archer") && *root.find("archer") == Tag::int_array({0, 31, 0, 3}),
                "the player's identity survives the first flight tick");
        const auto& actors = state.level(DimensionId::overworld).entities;
        require(actors.size() == 1 && actors.front().kind == EntityKind::arrow && actors.front().arrow().shot &&
                actors.front().arrow().shot->owner == bob && !actors.front().arrow().shot->ownerless,
                "only one owned arrow");
        m.kept("player arrow with a weapon");
    }
}
} // namespace

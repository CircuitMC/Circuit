// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "live_world.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/entity_data.hpp"
#include "../../src/server/command_data.hpp"
#include "../../src/server/scheduled_summon.hpp"
#include "../../src/server/wire.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/storage_edit.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <array>
#include <format>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace host = circuit::server;
namespace disk = circuit::storage;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr BlockPos start{2, 7, 2}, power{2, 7, 1}, link{3, 7, 2}, tail{4, 7, 2}, corner{3, 7, 3};
constexpr PlayerKey alice{62, 11};

struct Machine {
    const VersionBundle& bundle;
    host::ServerData data{};
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Machine(std::string_view id, bool enabled = true) : bundle(**BundleRegistry::select_for_replay(id, portal_rules)) {
        options.block_interpreter = host::command_interpreter(data);
        options.load_entity = host::entity_loader(data);
        options.store_number = host::storage_edit::assign;
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{27, 51};
        initial.next_entity_id = 1;
        restore(initial);
        step({ticket(12, {}, 1), SetGameRule{"randomTickSpeed", 0}, SetCommandBlocks{enabled}});
    }

    void restore(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 0, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 0, options, &state);
    }

    void save() {
        disk::Checkpoint c{std::string(bundle.id), std::string(portal_rules), 0, strict->dump(), {}};
        const auto bytes = disk::encode_checkpoint(c);
        const auto decoded = disk::decode_checkpoint(bytes);
        require(decoded && *decoded == c, "command memories, player names, power and pending pulse survive native recovery");
        restore(decoded->state);
    }

    CommandBody cell(BlockPos p, std::string_view token) const {
        const auto command = std::format("setblock {} {} {} {}", p.x, p.y, p.z, token);
        CommandQueue queue;
        require(host::enqueue_placement(host::command_words(command), {}, bundle, queue) && queue.size() == 1,
                "the block argument preserves command whitespace");
        return std::move(queue.drain().front().body);
    }

    WorldDump step(std::vector<CommandBody> input = {}) {
        TickInput tick{strict->time() + 1, admit(std::move(input))};
        auto replay = decode_tick_input(encode_tick_input(tick));
        require(replay && *replay == tick, "each internal command variant has an unambiguous history tag");
        strict->advance(tick.commands);
        oracle->advance(replay->commands);
        const auto actual = strict->dump();
        const auto expected = oracle->dump();
        require(actual == expected && digest(actual) == digest(expected) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence() &&
                strict->block_effects() == oracle->block_effects() &&
                std::ranges::equal(strict->score_updates(), oracle->score_updates()) &&
                std::ranges::equal(strict->storage_updates(), oracle->storage_updates()), "same command effects at the scheduled root");
        return actual;
    }

    CommandMemory memory(BlockPos pos = start) const {
        auto be = strict->block_entity(DimensionId::overworld, pos);
        require(be && *be && (**be).program && (**be).valid_program(), "a command cell owns a canonical memory");
        auto value = *(**be).program;
        auto tag = host::command_block_data(value, bundle.protocol, pos);
        require(host::read_command_data(tag, bundle.protocol) == value, "native memory survives its version's block data");
        return value;
    }
};

CIRCUIT_TEST("an impulse survives a short pulse and later conditions see actual preceding success") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, R"(command_block[facing=east]{Command:"setblock ~ ~1 ~ stone"})"),
                m.cell(link, R"(chain_command_block[facing=east,conditional=true]{auto:1b,Command:"setblock ~ ~1 ~ stone"})"),
                m.cell(tail, R"(chain_command_block[facing=east]{auto:1b,Command:"setblock ~ ~1 ~ stone"})")});
        m.save();
        const auto ran = m.step({place(power, blocks::redstone_block()), place(power, blocks::air())});
        require(!m.memory().powered && m.memory().condition, "a falling edge keeps the latched pulse");
        const auto last = m.memory(link).last;
        require(m.memory().success == 1 && m.memory(link).success == 1 && m.memory(tail).success == 1 &&
                last == static_cast<std::int64_t>(ran.time), "three cells in one scheduled tick");
        m.step({place(power, blocks::redstone_block())});
        m.step();
        require(!m.memory().success && !m.memory(link).condition && !m.memory(link).success &&
                m.memory(link).last == last && m.memory(tail).last > last, "unchanged is failure and an inactive link does not end a chain");
        const auto once = m.memory().last;
        m.step();
        require(m.memory().last == once, "held power is not a new edge");
    }
}

CIRCUIT_TEST("repeating blocks latch a condition one tick ahead and close over scheduled power loss") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, R"(command_block[facing=east]{SuccessCount:1})"),
                m.cell(link, R"(repeating_command_block[facing=east,conditional=true]{auto:1b,TrackOutput:0b,Command:"time set 100"})")});
        require(m.memory(link).condition && m.memory(link).success,
                "a repeating block samples the block behind it on activation");
        m.save(); // A repeating block has its next pulse queued here.
        m.step({place(start, blocks::air())});
        auto pulse = m.memory(link);
        require(pulse.success && !pulse.condition && pulse.output.empty(), "this pulse uses the old value, the next one sees air");
        m.step();
        require(!m.memory(link).success && m.memory(link).last == pulse.last, "a false condition clears success but does not run");
        m.step({place(link, blocks::air()), m.cell(start, R"(repeating_command_block{Command:"time set 42"})"),
                place(power, blocks::redstone_block())});
        m.step({place(power, blocks::air())});
        const auto last = m.memory().last;
        m.step();
        require(last > pulse.last && m.memory().last == last, "the already scheduled pulse is the last after power loss");
    }
}

CIRCUIT_TEST("the command limit counts links, including a corner and a same-tick revisit") {
    for (auto id : versions) {
        for (const auto remember : {true, false}) {
            Machine m(id);
            const std::string setting = remember ? "1b" : "0b";
            const auto node = [&](std::string_view facing, int n) {
                return std::format(R"(chain_command_block[facing={}]{{auto:1b,UpdateLastExecution:{},Command:"scoreboard players add count test {}"}})",
                                   facing, setting, n);
            };
            m.step({SetGameRule{"maxCommandChainLength", 8},
                    m.cell(start, R"(command_block[facing=east]{auto:1b,Command:"scoreboard objectives add test dummy"})"),
                    m.cell(link, node("south", 10)), m.cell(corner, node("north", 100))});
            const auto world = m.step();
            const auto board = Scoreboard::restore(world.scores.image());
            require(board && board->get({"count", "test"}) == (remember ? 110 : 440),
                    "a remembered cell terminates the cycle, otherwise eight links run");
            require((m.memory(link).last >= 0) == remember, "UpdateLastExecution controls the saved same-tick guard");
            m.save();
        }
    }
}

// clicks.txt records the survival pickaxe on a command block. Check the
// simulation as well as the session that normally stops the dig.
CIRCUIT_TEST("a survival break leaves command blocks and the held pickaxe intact") {
    for (auto id : versions) {
        Machine m(id);
        const ItemStack pick{circuit::gameplay::items::netherite_pickaxe, 1};
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 0}, SetPlayerSlot{alice, hotbar_first, pick},
                m.cell(start, "command_block"), m.cell(link, "chain_command_block"), m.cell(tail, "repeating_command_block")});
        const auto before = m.strict->dump();
        require(before.overworld().block_entities.size() == 3, "all three command blocks placed");
        const auto after = m.step({PlayerBreak{alice, start, true}, PlayerBreak{alice, link, true}, PlayerBreak{alice, tail, true}});
        require(after.overworld().blocks == before.overworld().blocks &&
                after.overworld().block_entities == before.overworld().block_entities, "all three modes keep their memory");
        require(m.strict->player(alice)->slots[hotbar_first] == pick, "no wear on a refused break");
    }
}

CIRCUIT_TEST("disabled command blocks and player editors never inherit authority from a saved command") {
    for (auto id : versions) {
        Machine m(id, false);
        m.step({m.cell(start, R"(command_block[facing=east]{auto:1b,Command:"setblock ~ ~1 ~ stone"})"),
                PlayerPresence{alice, {0.5, 7., 2.5}}, PlayerMode{alice, 0}, BindPlayerName{alice, "Alice"}});
        const auto cold = m.step();
        require(!m.memory().success && m.memory().last >= 0 && state_at(cold, {2, 8, 2}).is_air(), "no execution while disabled");
        m.save();
        const EditCommandBlock edit{alice, start, CommandBlockMode::automatic, "setblock ~ ~1 ~ stone", true, false, true};
        m.step({SetCommandBlocks{true}, edit});
        require(command_cell::mode(state_at(m.strict->dump(), start)) == CommandBlockMode::redstone, "survival cannot edit");
        m.step({PlayerMode{alice, 1}, edit});
        require(m.memory().success == 1 && m.strict->player(alice)->profile.command_name == "Alice", "named creative edit after restart");
        m.step({EditCommandBlock{alice, start, CommandBlockMode::automatic, "op Alice", true, false, true}});
        m.step();
        require(!m.memory().success, "a privileged sender cannot give its permission to a command block");
    }
}

CIRCUIT_TEST("command text that NBT cannot hold never reaches a command block") {
    const auto repeat = [](std::string_view unit, std::size_t count) {
        std::string out;
        while (count-- > 0) out += unit;
        return out;
    };
    // 32,767 UTF-16 units fit the packet, but an NBT string holds 65,535
    // bytes of modified UTF-8, where a supplementary character takes six.
    const auto wide = repeat("\u754c", 21845), over = wide + "\u754c", astral = repeat("\U0001F600", 10923);
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"}, m.cell(start, "command_block")});
        const auto edit = [&](std::string text) {
            m.step({EditCommandBlock{alice, start, CommandBlockMode::redstone, std::move(text), true, false, false}});
            return m.memory().command;
        };
        require(edit(wide) == wide, "the longest text that fits");
        m.save();
        require(edit(over) == wide && edit(astral) == wide && edit(repeat("\u754c", 32767)) == wide, "longer texts leave the block as it was");
        require(edit(repeat("a", 32767)).size() == 32767, "ASCII text is limited by its length alone");

        // The same limit for text that a command writes.
        for (const auto& text : {over, astral}) {
            auto data = circuit::protocol::nbt::Tag::compound();
            data.set("id", circuit::protocol::nbt::Tag::string("minecraft:command_block"));
            data.set("Command", circuit::protocol::nbt::Tag::string(text));
            require(!host::read_command_data(data, m.bundle.protocol) && !host::changed_command_data(data, m.bundle.protocol), "command data");
        }
        auto named = circuit::protocol::nbt::Tag::compound();
        named.set("id", circuit::protocol::nbt::Tag::string("minecraft:command_block"));
        named.set("CustomName", circuit::protocol::nbt::Tag::string('"' + over + '"'));
        require(!host::read_command_data(named, m.bundle.protocol), "a name NBT cannot hold");
        named.set("CustomName", circuit::protocol::nbt::Tag::string("\"x\""));
        named.set("LastOutput", circuit::protocol::nbt::Tag::string('"' + over + '"'));
        require(!host::read_command_data(named, m.bundle.protocol), "an output NBT cannot hold");

        // Literals inside one command.
        const auto run = [&](const std::string& text) {
            m.step({EditCommandBlock{alice, start, CommandBlockMode::automatic, text, true, false, true}});
            m.step();
        };
        run("say " + repeat("\u754c", 21840));
        require(m.memory().success == 1, "a long message is sent");
        run("say " + repeat("\U0001F600", 10920));
        run("data modify storage probe:long text set value \"" + repeat("\U0001F600", 10910) + "\"");
        run("data modify storage probe:long text set value \"" + repeat("\u754c", 21800) + "\"");
        m.save();
    }
}

CIRCUIT_TEST("chain storage writes are visible to the next member in the same scheduled root") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, R"(command_block[facing=east]{auto:1b,Command:"data modify storage probe:block count set value 7"})"),
                m.cell(link, R"(chain_command_block[facing=east]{auto:1b,Command:"execute if data storage probe:block count run setblock ~ ~1 ~ stone"})")});
        const auto state = m.step();
        require(!state.command_storage.empty() && state_at(state, {3, 8, 2}) == blocks::stone(),
                "a later command observes the committed document immediately");
        m.save();
    }
}
CIRCUIT_TEST("one scheduled source has no inherited player, targets a named login and publishes each message once") {
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"}});
        m.save();
        m.step({m.cell(start, R"(command_block[facing=east]{auto:1b,Command:"/say two  words"})"),
                m.cell(link, R"(chain_command_block[facing=east]{auto:1b,Command:"tell Alice hi"})"),
                m.cell(tail, R"(chain_command_block[facing=east]{auto:1b,Command:"tell @s nope"})")});
        const auto& out = m.strict->block_effects().messages;
        require(out.size() == 2 && out[0].broadcast && !out[0].minimal.empty() &&
                !out[1].broadcast && out[1].audience == std::vector{alice}, "public and private chat have distinct audiences");
        require(m.memory().output.empty() && m.memory(link).success && !m.memory(tail).success,
                "chat sends no last output and the block owns no player identity");
        m.step();
        require(m.strict->block_effects().messages.empty(), "no resend on the next tick");
    }
}


CIRCUIT_TEST("stored message counts follow recipients and chain success follows execution frames") {
    constexpr PlayerKey bob{23, 11};
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                PlayerPresence{bob, {4.5, 7., 3.5}}, PlayerMode{bob, 1}, BindPlayerName{bob, "Bob"},
                m.cell(start, "command_block"), m.cell(power, "command_block")});
        const auto run = [&](int x, std::string_view command, int count, std::size_t packets) {
            const BlockPos pos{x, 8, 2};
            auto cell = std::format(R"(command_block{{auto:1b,Command:'execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run {}'}})", command);
            m.step({m.cell(pos, cell)});
            require(m.memory().success == count && m.memory(pos).success == (count > 0) &&
                    m.memory(power).success == (count > 0) && m.strict->block_effects().messages.size() == packets,
                    command.data());
        };
        run(3, "say hello @a", 1, 1);
        run(4, "me waves", 1, 1);
        run(5, "w @a hello", 2, 1);
        run(6, "execute as Alice run msg @a hi", 2, 3);
        run(7, R"(tellraw @a "hello")", 2, 1);
        run(8, "title @a times 4 5 6", 2, 1);
        run(9, "title @s clear", 0, 0);
    }
}

CIRCUIT_TEST("scheduled summons use the command center and the resolved execution frame") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, R"(command_block[facing=east]{Command:"summon minecraft:minecart ~1 ~2 ~"})"),
                m.cell(link, R"(chain_command_block[facing=east,conditional=true]{auto:1b,Command:"execute positioned 12.25 11 6.75 run summon minecart"})"),
                m.cell(tail, R"(chain_command_block[facing=east]{auto:1b,Command:"summon minecart 2000 7 2"})")});
        m.save();
        const auto state = m.step({place(power, blocks::redstone_block())});
        require(m.memory().success == 1 && m.memory(link).success == 1 && !m.memory(tail).success,
                "an unloaded destination fails without undoing preceding summons");
        require(!state.levels.empty() && state.levels.front().entities.size() == 2, "two real actor births");
        const auto& actors = state.levels.front().entities;
        require(actors[0].kind == EntityKind::minecart && actors[1].kind == EntityKind::minecart &&
                actors[0].position.x == 3.5 && actors[0].position.z == 2.5 &&
                actors[1].position.x == 12.25 && actors[1].position.z == 6.75,
                "neither actor is snapped a second time");
        require(std::ranges::count(m.strict->trace(), TraceKind::command_applied, &TraceRecord::kind) == 1,
                "the pulse is the only external input");
        m.save();
        require(m.step().levels.front().entities.size() == 2, "a latched command cannot rerun on restart");
    }
}

CIRCUIT_TEST("an impulse can drop its own power and accept the next edge after recovery") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, R"(command_block{Command:"setblock ~ ~ ~-1 air"})")});
        for (int cycle = 0; cycle != 2; ++cycle) {
            const auto state = m.step({place(power, blocks::redstone_block())});
            const auto live = m.memory();
            require(!live.powered && live.condition && live.success == 1 &&
                    live.last == static_cast<std::int64_t>(state.time), "an inner power edge survives the outer reply");
            m.save();
        }
    }
}

CIRCUIT_TEST("command components are bounded network tags of the world's text format") {
    using namespace circuit;
    CommandMemory value;
    value.name = Blob({std::byte{8}, std::byte{0}});
    require(!gameplay::command_cell::valid_memory(value), "reject a truncated string before storage or publication");
    value.name = host::command_text(protocol::nbt::Tag::string("plain"));
    require(gameplay::command_cell::valid_memory(value, 772) && !gameplay::command_cell::valid_memory(value, 769),
            "legacy command names contain serialized JSON");
    value.name = host::command_text(protocol::nbt::Tag::string(R"("plain")"));
    require(gameplay::command_cell::valid_memory(value, 769), "legacy quoted component");
    value.output = host::command_text(protocol::nbt::Tag::int_(7));
    require(!gameplay::command_cell::valid_memory(value, 772), "a scalar is not a chat component");
}

CIRCUIT_TEST("forked block commands count successful executions and keep distinct player identities") {
    constexpr PlayerKey bob{23, 11}, carol{23, 19};
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                PlayerPresence{bob, {4.5, 7., 3.5}}, PlayerMode{bob, 1}, BindPlayerName{bob, "Bob"},
                PlayerPresence{carol, {7.5, 7., 3.5}}, PlayerMode{carol, 1}, BindPlayerName{carol, "Carol"}});
        m.save();
        m.step({m.cell(start, R"(command_block[facing=east]{auto:1b,Command:"execute as @a at @s run msg @s hello"})"),
                m.cell(link, R"(chain_command_block[facing=east]{auto:1b,Command:"execute as @a run fill ~ ~3 ~ ~2 ~3 ~ stone"})"),
                m.cell(tail, R"(chain_command_block[facing=east]{auto:1b,Command:"execute as @a run return 12"})")});
        require(m.memory().success == 3 && m.memory(link).success == 1 && m.memory(tail).success == 3,
                "the second and third fill are unchanged and each explicit return succeeds");
        // The operators also read about the fill (output-*.txt).
        auto sent = m.strict->block_effects().messages;
        require(std::erase_if(sent, [](const auto& message) { return message.operators; }) == 1, "one changed fill");
        require(sent.size() == 6, "three pairs of outgoing and incoming whispers");
        for (const auto id : {alice, bob, carol})
            require(std::ranges::count_if(sent, [&](const auto& message) {
                return !message.broadcast && message.audience == std::vector{id};
            }) == 2, "each player receives both sides of their own private message");
        m.step({m.cell({2, 12, 2}, R"(command_block[facing=east]{auto:1b,Command:"execute as @p run tell @s nearest"})"),
                m.cell({3, 12, 2}, R"(chain_command_block[facing=east]{auto:1b,Command:"execute if entity @a run gamerule randomTickSpeed 1"})"),
                m.cell({4, 12, 2}, R"(chain_command_block[facing=east]{auto:1b,Command:"execute as @a run return fail"})")});
        const auto& effects = m.strict->block_effects();
        // Operators also read the game rule that the second block changed.
        require(std::ranges::count(effects.messages, false, &rt::BlockMessage::operators) == 2 &&
                effects.messages.size() == 3 && effects.messages.front().audience == std::vector{alice} &&
                effects.rules.size() == 1 && effects.rules.front().value == 1 && !m.memory({4, 12, 2}).success,
                "position selection starts at the block, a guard runs once, and failures do not count");
    }
}

CIRCUIT_TEST("inventory commands give in portions, count without deleting and clear per player") {
    constexpr PlayerKey bob{23, 11};
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                PlayerPresence{bob, {4.5, 7., 3.5}}, PlayerMode{bob, 1}, BindPlayerName{bob, "Bob"}});
        m.step({m.cell(start, "command_block"),
                m.cell(link, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 run give @a apple 65"})")});
        require(m.memory().success == 2 && m.memory(link).success == 1, "two recipients and one successful leaf");
        m.step({m.cell(tail, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 run clear @a apple 0"})")});
        require(m.memory().success == 130, "test mode counts every matching item");
        m.save();
        m.step({m.cell(corner, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 run clear @a apple 63"})")});
        require(m.memory().success == 126 && m.memory(corner).success == 1, "each player gets an independent allowance");
        for (auto key : {alice, bob}) {
            const auto inv = m.strict->player(key);
            require(inv && inv->slots[hotbar_first].count == 1 && inv->slots[hotbar_first + 1].count == 1,
                    "inventory order starts at the hotbar");
        }
        m.step({m.cell({8, 7, 2}, R"(command_block{auto:1b,Command:"execute as Alice run clear"})")});
        require(m.strict->player(alice)->slots[hotbar_first].empty() &&
                !m.strict->player(bob)->slots[hotbar_first].empty(), "implicit target follows the executor");
    }
}

CIRCUIT_TEST("item modify in a chain replays the slot read, the new stack and its saved components") {
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"}});
        m.step({m.cell(start, R"(command_block[facing=east]{auto:1b,Command:"item replace entity Alice hotbar.0 with stick"})"),
                m.cell(link, R"(chain_command_block[facing=east]{auto:1b,Command:'item modify entity Alice hotbar.0 {function:"set_count",count:7}'})"),
                m.cell(tail, R"(chain_command_block[facing=east]{auto:1b,Command:'item modify entity Alice hotbar.0 {"function":"minecraft:set_custom_data","tag":"{a:1}"}'})")});
        const auto stack = m.strict->player(alice)->slots[hotbar_first];
        require(stack.count == 7 && stack.components.value_bytes() > 0, "both modifiers applied in order");
        m.save();
        require(m.strict->player(alice)->slots[hotbar_first] == stack, "the modified stack survives recovery");
    }
}

CIRCUIT_TEST("a chain copies block contents into personal storage and recovers the exact stack") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell({2, 7, 4}, "chest"), PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1},
                BindPlayerName{alice, "Alice"}});
        m.step({m.cell(start, R"(command_block[facing=east]{auto:1b,Command:"item replace block ~ ~ ~2 container.0 with stick 4"})"),
                m.cell(link, R"(chain_command_block[facing=east]{auto:1b,Command:"item replace entity Alice enderchest.0 from block 2 7 4 container.0"})"),
                m.cell(tail, R"(chain_command_block[facing=east]{auto:1b,Command:"item replace entity Alice enderchest.0 from entity Alice enderchest.0"})")});
        require(m.memory().success && m.memory(link).success && m.memory(tail).success, "identical replacement succeeds");
        m.save();
        m.step({m.cell(corner, R"(command_block{auto:1b,Command:"execute as Alice run item replace entity @s weapon.mainhand from entity @s enderchest.0"})")});
        const auto inv = m.strict->player(alice);
        require(inv && inv->ender.front().count == 4 && inv->slots[hotbar_first] == inv->ender.front(),
                "the destination receives a copy after recovery");
    }
}

CIRCUIT_TEST("framed loot rolls at its origin, counts accepted stacks and succeeds on zero") {
    namespace gp = circuit::gameplay;
    struct Gift : gp::RewardTable {
        std::string name;
        const std::string& sequence() const noexcept override { return name; }
        gp::SequenceIdHash sequence_hash() const noexcept override { return {}; }
        std::optional<std::vector<ItemStack>> roll(const gp::GameData&, gp::RewardRandom&,
                                                  const gp::RewardContext& env) const override {
            if (!env.position || !env.subject.type.empty()) return {};
            return std::vector<ItemStack>{{gp::items::apple, 4}};
        }
    };
    for (auto id : versions) {
        Machine m(id);
        auto game = std::make_shared<gp::GameData>();
        game->reward_tables.emplace("lab:gift", std::make_shared<const Gift>());
        m.options.data = m.data.game = game;
        m.restore(m.strict->dump());
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                m.cell(start, "command_block"), m.cell(power, "command_block"), m.cell({2, 7, 4}, "barrel")});
        const auto run = [&](BlockPos point, std::string_view command, int accepted, bool success) {
            const auto text = std::string("command_block{auto:1b,Command:\"execute store result block 2 7 2 SuccessCount int 1 ") +
                "store success block 2 7 1 SuccessCount int 1 run " + std::string(command) + "\"}";
            m.step({m.cell(point, text)});
            require(m.memory().success == accepted && m.memory(power).success == success &&
                    m.memory(point).success == success, "success and stack count travel separately");
        };
        run(link, "loot give Alice loot lab:gift", 1, true);
        require(m.strict->player(alice)->slots[hotbar_first].count == 4, "one accepted stack of four");
        run(tail, "loot spawn 6 8 2 loot {}", 0, true);
        run(corner, "loot insert 2 7 4 loot lab:gift", 1, true);
        run({5, 7, 2}, "loot insert 10 7 4 loot lab:gift", 0, false);
        std::vector<CommandBody> fill;
        for (std::uint8_t i = 9; i <= hotbar_first + 8; ++i)
            fill.emplace_back(SetPlayerSlot{alice, i, {gp::items::apple, static_cast<std::uint8_t>(i == hotbar_first ? 63 : 64)}});
        for (std::uint8_t i = 0; i < 27; ++i)
            fill.emplace_back(InsertItem{{2, 7, 4}, i, {gp::items::apple, 64}, true});
        m.step(std::move(fill));
        m.save();
        run({6, 7, 2}, "loot give @a loot lab:gift", 0, true);
        require(m.strict->player(alice)->slots[hotbar_first].count == 64, "a partial insertion still changes inventory");
        run({7, 7, 2}, "loot insert 2 7 4 loot lab:gift", 1, true);
        run({8, 7, 2}, "loot spawn 6 8 2 loot lab:gift", 1, true);
    }
}

CIRCUIT_TEST("rules and difficulty retain successful zero and distinguish repeated difficulty assignments") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, "command_block"), m.cell(power, "command_block"), SetDifficulty{2}});
        const auto run = [&](int x, std::string_view command, int value, bool success) {
            const BlockPos point{x, 8, 2};
            auto text = std::format(R"(command_block{{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run {}"}})", command);
            m.step({m.cell(point, text)});
            require(m.memory().success == value && m.memory(power).success == success &&
                    m.memory(point).success == success, command.data());
        };
        run(3, "gamerule doWeatherCycle false", 0, true);
        run(4, "gamerule doWeatherCycle", 0, true);
        run(5, "gamerule randomTickSpeed 32", 32, true);
        run(6, "difficulty hard", 0, true);
        run(7, "difficulty hard", 0, false);
        m.save();
        run(8, "difficulty", 3, true);
        run(9, "defaultgamemode creative", 0, true);
        require(m.strict->globals().default_game_mode == 1, "default written to world state");
    }
}

CIRCUIT_TEST("command teleports resolve each actor once and transfer the authoritative presence") {
    constexpr PlayerKey bob{23, 11};
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                PlayerPresence{bob, {4.5, 7., 3.5}}, PlayerMode{bob, 1}, BindPlayerName{bob, "Bob"},
                m.cell(start, "command_block")});
        const auto run = [&](int x, std::string_view command, int result, int successes) {
            const BlockPos cell{x, 8, 2};
            auto text = std::format(R"(command_block{{auto:1b,Command:'execute store result block 2 7 2 SuccessCount int 1 run {}'}})", command);
            m.step({m.cell(cell, text)});
            require(m.memory().success == result && m.memory(cell).success == successes, command.data());
        };
        run(3, "tp @a 0 9 6 -330 135", 2, 1);
        const auto& moved = m.strict->block_effects().transports;
        require(moved.size() == 2 && moved[0].request.pitch == 135 && moved[1].request.yaw == 30,
                "the client receives wrapped, unclamped angles");
        for (auto key : {alice, bob}) {
            const auto inv = m.strict->player(key);
            require(inv->avatar->position == Vec3{.5, 9., 6.5} && inv->avatar->pitch == 90, "clamped authoritative pose");
        }
        run(4, "rotate Alice 390 120", 1, 1);
        require(m.strict->player(alice)->avatar->yaw == 30 && m.strict->block_effects().transports.size() == 1,
                "raw rotation requires a later movement packet");
        run(5, "execute as Alice run teleport ~1 ~0.5 ~1", 1, 1);
        require(m.strict->player(alice)->avatar->position == Vec3{6.5, 9., 3.5} &&
                m.strict->block_effects().transports[0].request.relative == 31, "as preserves the block origin");
        run(6, "tp Bob Alice", 1, 1);
        run(7, "tp @s Bob", 0, 0);
        run(8, "execute in minecraft:the_nether run tp Alice 5 70 5 42 -30", 1, 1);
        m.save();
        const auto state = m.strict->dump();
        require(m.strict->player(alice)->avatar->dimension == DimensionId::the_nether &&
                state.level(DimensionId::the_nether).presences.size() == 1 &&
                state.overworld().presences.size() == 1, "exactly one membership per actor");
    }
}

CIRCUIT_TEST("the shared spawn uses the block execution frame, overworld dimension and a wrapped yaw") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, "command_block"), m.cell(power, "command_block")});
        const auto run = [&](int x, std::string_view command, int value, bool success = true) {
            const BlockPos pos{x, 8, 2};
            auto cell = std::format(R"(command_block{{auto:1b,Command:'execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run {}'}})", command);
            m.step({m.cell(pos, cell)});
            require(m.memory().success == value && m.memory(power).success == success &&
                    m.memory(pos).success == success, command.data());
        };
        constexpr SetWorldSpawn first{{3, -60, 4}, 75};
        run(3, "execute positioned 3.2 -59.6 4.1 rotated 55 3 run setworldspawn ~ ~ ~ ~20", 1);
        require(m.strict->globals().world_spawn == first && m.oracle->globals().world_spawn == first, "floor the point");
        m.save();
        run(4, "execute in minecraft:the_nether run setworldspawn 12 51 3 68", 0);
        run(5, "execute in minecraft:the_end run setworldspawn 2 80 3 52", 0);
        require(m.strict->globals().world_spawn == first, "other dimensions do not change the shared spawn");
        run(6, "setworldspawn 5 600 5 -180", 1);
        run(7, "setworldspawn 5 600 5 -180", 1);
        run(8, "setworldspawn 31000000 99 0 -900", 0, false);
        require(m.strict->globals().world_spawn == SetWorldSpawn{{5, 600, 5}, -180}, "height and unchanged commands");
        run(9, "setworldspawn", 1);
        require(m.strict->globals().world_spawn == SetWorldSpawn{{9, 8, 2}, 0}, "default uses this command cell");
    }
}

CIRCUIT_TEST("forced defaults and player commands distinguish an unchanged mode from a failed effect") {
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                m.cell(start, "command_block"), m.cell(power, "command_block"), SetCommandBlocks{true, true}});
        m.save();
        const auto run = [&](int x, std::string_view command, int value, bool success) {
            const BlockPos point{x, 8, 2};
            auto text = std::format(R"(command_block{{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run {}"}})", command);
            m.step({m.cell(point, text)});
            require(m.memory().success == value && m.memory(power).success == success &&
                    m.memory(point).success == success, command.data());
        };
        run(3, "defaultgamemode spectator", 1, true);
        require(m.strict->player(alice)->avatar->game_mode == 3, "the override survives a checkpoint");
        run(4, "gamemode spectator @a", 0, true);
        run(5, "gamemode survival Alice", 1, true);
        run(6, "effect give @a speed 30", 1, true);
        run(7, "effect give @a speed 5", 0, false);
        m.save();
        run(8, "effect clear Alice", 1, true);
        run(9, "effect clear Alice", 0, false);
        m.step({SetCommandBlocks{true}});
        m.save();
        run(10, "defaultgamemode creative", 0, true);
        require(m.strict->player(alice)->avatar->game_mode == 0, "the override can be cleared");
        run(11, "kill @s", 0, false);
        run(12, "kill Alice", 1, true);
        require(m.strict->player(alice)->avatar->living.dead, "kill follows the player death path");
    }
}

CIRCUIT_TEST("experience changes rescale fractional progress and spawn points retain the execution frame") {
    constexpr PlayerKey bob{23, 11};
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                PlayerPresence{bob, {4.5, 7., 3.5}}, PlayerMode{bob, 1}, BindPlayerName{bob, "Bob"},
                m.cell(start, "command_block")});
        const auto run = [&](int x, std::string_view command, int value, bool success = true) {
            const BlockPos point{x, 7, 2};
            auto text = std::format(R"(command_block{{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 run {}"}})", command);
            m.step({m.cell(point, text)});
            require(m.memory().success == value && m.memory(point).success == success, command.data());
        };
        run(3, "experience set Alice 5 levels", 1);
        run(4, "xp set @a 9 points", 2);
        run(5, "xp set @a 19 points", 0, false);
        run(6, "xp query Bob points", 0);
        run(7, "xp set @a 0 levels", 2);
        run(8, "experience query Alice points", 3);
        run(9, "experience add Alice -12 points", 1);
        run(10, "execute as Alice run xp query @s levels", 0);
        run(11, "spawnpoint", 0, false);
        run(12, "spawnpoint @a ~ ~1 ~ 370", 2);
        m.save();
        for (const auto key : {alice, bob}) {
            const auto point = m.strict->player(key)->avatar->respawn;
            require(point && point->forced && point->position == BlockPos{12, 8, 2} && point->angle == 10,
                    "the command owns the origin and normalized angle");
        }
    }
}

CIRCUIT_TEST("block score queries report success per branch even without a destination") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, R"(command_block[facing=east]{auto:1b,Command:"scoreboard objectives add cm dummy"})"),
                m.cell(link, R"(chain_command_block[facing=east]{auto:1b,Command:"scoreboard players set a cm 0"})"),
                m.cell(tail, R"(chain_command_block[facing=east]{auto:1b,Command:"scoreboard players get a cm"})")});
        require(m.memory().success && m.memory(link).success && m.memory(tail).success,
                "success is independent of the numeric result");
    }
}

CIRCUIT_TEST("block data can arm an existing command without replacing or repeatedly firing it") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, R"(command_block[facing=east]{Command:"say init"})")});
        const auto old = m.memory();
        CommandMemory next = old;
        next.automatic = true;
        const ChangeBlockData update{start, CommandRecord(old), CommandRecord(next)};
        m.step({update});
        const auto live = m.memory();
        require(live.success && live.automatic && live.condition && m.strict->block_effects().messages.size() == 1,
                "changing auto from false to true starts one impulse");
        m.save();
        m.step({update});
        require(m.memory() == live && m.strict->block_effects().messages.empty(), "a stale replacement is rejected");
        m.step({m.cell(link, R"(command_block[facing=east]{auto:1b,Command:"data merge block ~-1 ~ ~ {Command:'say new'}"})"),
                m.cell(tail, R"(chain_command_block[facing=east]{auto:1b,Command:"data modify block ~-2 ~ ~ SuccessCount set value 8"})")});
        require(m.memory(link).success == 1 && m.memory(tail).success == 1 &&
                m.memory().command == "say new" && m.memory().success == 8, "successive edits see the previous memory");
        m.step();
        require(m.strict->block_effects().messages.empty() && m.memory().last == live.last,
                "keeping auto true does not restart the command");
        m.step({m.cell(corner, R"(command_block{auto:1b,Command:"data remove block ~-1 ~ ~-1 Command"})")});
        require(m.memory(corner).success && m.memory().command.empty() && m.memory().success == 8,
                "removing the command does not remove its output counter");
    }
}

CIRCUIT_TEST("an executing command block can replace its own command while retaining the result") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, R"(command_block{auto:1b,Command:"data merge block ~ ~ ~ {Command:'say swapped',auto:0b}"})")});
        const auto memory = m.memory();
        require(memory.success == 1 && !memory.automatic && memory.command == "say swapped",
                "the outer dispatch saves its verdict into the edited record");
        m.save();
        m.step({place(power, blocks::redstone_block())});
        require(m.strict->block_effects().messages.size() == 1 && m.memory().last > memory.last,
                "the next pulse runs the newly saved command");
    }
}


CIRCUIT_TEST("a command cart runs on every fourth vehicle turn with its own selector and preserved delay") {
    for (auto version : versions) {
        Machine m(version);
        const host::Wire codec(m.bundle.protocol);
        const auto world = DimensionId::overworld;
        auto summon = host::prepare_summon(m.bundle, codec,
            R"(summon command_block_minecart 2.5 7.0625 2.5 {Command:"execute if entity @s[type=command_block_minecart] run time query gametime",SuccessCount:26})",
            world, {});
        require(summon.body != nullptr, "the parser carries the cart memory");
        m.step({place({2, 6, 2}, blocks::stone()), place(start, blocks::rail(blocks::RailKind::activator)),
                place(link, blocks::redstone_block()), PlayerPresence{alice, {11., 7., 2.5}}, PlayerMode{alice, 1}});
        m.step({*summon.body});
        const auto read = [&] {
            const auto current = m.strict->entity(world, {1});
            require(current && current->kind == EntityKind::minecart &&
                    current->minecart().load.type() == CartType::command, "a live command cart");
            return std::get<CommandCart>(current->minecart().load->device);
        };
        if (!m.strict->entity(world, {1}).value().tick_count) m.step();
        require(read().wait == 3 && !read().program->success, "a nonempty summon command was just installed");
        m.step();
        m.save();
        m.step();
        require(read().wait == 1 && read().program->last == -1, "no early activation across recovery");
        const auto first = m.step().time;
        require(read().wait == 4 && read().program->success == 1 &&
                read().program->last == static_cast<std::int64_t>(first), "vehicle self selector");
        EditCommandBlock edit{alice, {}, CommandBlockMode::sequence, "time query daytime", false, false, false, {1}};
        m.step({edit});
        require(read().wait == 3 && !read().program->success && read().program->output.empty() &&
                read().program->command == edit.command && read().program->last == static_cast<std::int64_t>(first),
                "reprogramming clears the count without restarting the timer");
        edit.command = "say denied";
        m.step({PlayerMode{alice, 0}, edit});
        m.step();
        require(read().wait == 1 && read().program->command == "time query daytime", "a survival edit has no effect");
        m.step();
        require(read().program->success == 1 && read().program->last == static_cast<std::int64_t>(first + 4) &&
                read().program->output.empty(), "execution without output tracking");
    }
}

CIRCUIT_TEST("a block sends its command to the editor and a cart shows it to both viewers") {
    using circuit::protocol::nbt::Tag;
    for (auto id : versions) {
        live::Live s(id, nullptr);
        const auto bob = s.join({8, 7}, "Bob");
        s.command("gamemode creative");
        s.turn();
        s.turn();
        const auto protocol = s.config.bundle().protocol;
        const auto carries = [](const auto& packets, std::string_view text) {
            return std::ranges::any_of(packets, [&](const auto& packet) {
                return std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()).contains(text);
            });
        };
        std::size_t editor = s.network->delivered(s.id).frames.size(), viewer = s.network->delivered(bob).frames.size();
        CommandMemory memory;
        memory.command = "say private-block";
        SetBlock block{{9, 0, 8}, registry_block("command_block").raw(), {}, true};
        block.program = CommandRecord(memory);
        s.turn({block});
        require(!carries(s.selected(s.id, editor, "block_entity_data"), memory.command), "placement keeps the text private");
        s.use(block.pos);
        s.turn();
        require(carries(s.selected(s.id, editor, "block_entity_data"), memory.command) &&
                !carries(s.selected(bob, viewer, "block_entity_data"), memory.command), "only the editor reads the block");

        memory.command = "say visible-cart";
        memory.output = host::command_text(Tag::string(protocol == 769 ? R"("tracked result")" : "tracked result"));
        SummonEntity cart{"minecraft:command_block_minecart", {8.5, 1.0625, 10.5}, {}};
        cart.cart.emplace().device = CommandCart{CommandRecord(memory)};
        s.turn({place({8, 0, 10}, blocks::stone()), place({8, 1, 10}, blocks::rail()), cart});
        s.turn();
        for (const auto& packets : {s.selected(s.id, editor, "set_entity_data"), s.selected(bob, viewer, "set_entity_data")})
            require(carries(packets, memory.command) && carries(packets, "tracked result"), "both viewers track the cart");
    }
}

CIRCUIT_TEST("a cart editor packet uses the wire entity number and a single output flag") {
    for (int version : {769, 772}) {
        const host::Wire codec(version);
        const auto bytes = circuit::protocol::Writer().varint(1027).string("time query day").boolean(true).take();
        const auto packet = version == 769 ? 0x35 : 0x36;
        circuit::protocol::Reader reader(bytes);
        auto result = codec.parse_play(packet, reader);
        require(result && *result && !reader.remaining(), "complete edit packet");
        const auto& edit = std::get<host::intent::CommandBlock>(**result);
        require(edit.cart == 1027 && edit.command == "time query day" && edit.flags == 1, "cart identity and payload");
        circuit::protocol::Reader short_reader(std::span<const std::byte>{bytes}.first(bytes.size() - 1));
        require(!codec.parse_play(packet, short_reader), "a truncated flag is rejected");
    }
}


CIRCUIT_TEST("success counts survive side subtraction, the next comparator and a native restore") {
    for (auto id : versions) {
        Machine m(id);
        const auto below = [](BlockPos p) { return p.relative(Direction::down); };
        const auto output = [&](BlockPos p) {
            const auto box = m.strict->block_entity(DimensionId::overworld, p);
            require(box && *box && (**box).kind == BlockType::comparator, "existing comparator");
            return (**box).signal;
        };
        m.step({place(below(link), blocks::stone()), place(below(tail), blocks::stone()),
                place(link, blocks::comparator(Direction::east, true)),
                place(tail, blocks::comparator(Direction::east)), place(corner, blocks::redstone_block()),
                m.cell(start, R"(command_block{SuccessCount:777})")});
        for (unsigned i = 0; i < 5; ++i) m.step();
        require(output(link) == 762 && output(tail) == 762, "a comparator does not clip a command success count");
        m.save();
        require(output(link) == 762 && output(tail) == 762, "the wider field is preserved across both readers");
        m.step({m.cell({7,7,2}, R"(command_block{auto:1b,Command:"data merge block 3 7 2 {OutputSignal:600}"})")});
        require(output(link) == 600 && m.memory({7,7,2}).success == 1, "data directly assigned the saved signal");
        m.step({ChangeBlockData{link, {}, {}, ChangeBlockData::Output{762, 9}}});
        m.step();
        require(output(link) == 600 && output(tail) == 600, "the stale write failed and the next diode sampled 600");
        auto old = m.memory();
        auto cell = old;
        cell.success = -5;
        m.step({ChangeBlockData{start, CommandRecord(old), CommandRecord(cell)}});
        for (unsigned i = 0; i < 5; ++i) m.step();
        require(output(link) == 0 && output(tail) == 0, "a negative count does not power either diode");
    }
}


CIRCUIT_TEST("stores capture a signed block result at the modifier and deliver the actual fill count") {
    for (auto version : versions) {
        Machine m(version);
        m.step({m.cell(start, "command_block"),
                m.cell(link, R"(command_block{auto:1b,Command:"scoreboard objectives add kept dummy"})")});
        m.step({m.cell(tail, R"(command_block{auto:1b,Command:"scoreboard players set value kept 121"})")});
        m.step({m.cell({5, 7, 2}, R"(command_block{auto:1b,Command:"execute store result block ~-3 ~ ~ SuccessCount double -1.1 run scoreboard players get value kept"})")});
        require(m.memory().success == -134, "a stored double is floored when the command cell reads it");
        m.step({m.cell({6, 7, 2}, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int -1.1 run scoreboard players get value kept"})")});
        require(m.memory().success == -133, "an int store truncates before the block reads it");
        m.save();
        m.step({m.cell({7, 7, 2}, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount byte 2.51 run scoreboard players get value kept"})")});
        require(m.memory().success == 47, "the byte store narrows after multiplication");
        m.step({m.cell({8, 7, 2}, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 run fill 1 8 4 4 8 4 stone"})")});
        require(m.memory().success == 4, "four actual changes");
        m.step({m.cell({9, 7, 2}, R"(command_block{auto:1b,Command:"execute store success block 2 7 2 SuccessCount int 11 run fill 1 8 4 4 8 4 stone"})")});
        require(m.memory().success == 0, "unchanged fill reports failure");
        m.step({m.cell({10, 7, 2}, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 2 store result block 2 7 2 SuccessCount int 3 run scoreboard players get value kept"})")});
        require(m.memory().success == 363, "the second assignment sees the first projection");
    }
}


CIRCUIT_TEST("stored summons report the actor that was admitted in the live world") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, "command_block"), m.cell(power, "command_block"),
                m.cell(link, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run summon minecart 7 8 2"})")});
        m.step();
        require(m.memory().success == 1 && m.memory(power).success == 1 && m.memory(link).success == 1,
                "successful spawn and both callbacks");
        m.save();
        constexpr BlockPos far{5, 8, 2};
        m.step({m.cell(far, R"(command_block{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run summon minecart 2000 8 2"})")});
        m.step();
        require(!m.memory().success && !m.memory(power).success && !m.memory(far).success,
                "a spawn outside the loaded area cannot publish a positive result");
        m.save();
    }
}


CIRCUIT_TEST("kill reports the bound audience and leaves a dying animal outside subsequent selectors") {
    for (auto id : versions) {
        Machine m(id);
        constexpr auto level = DimensionId::overworld;
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                m.cell(start, "command_block"), m.cell(power, "command_block"), SetGameRule{"doMobLoot", 0}});
        m.step({SpawnAnimal{.species = AnimalSpecies::cow, .position = {5.5, 8., 3.5}},
                SpawnAnimal{.species = AnimalSpecies::cow, .position = {8.5, 8., 3.5}}});
        const auto run = [&](int x, std::string_view command, int value) {
            const BlockPos point{x, 8, 2};
            const auto text = std::format(R"(command_block{{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run {}"}})", command);
            m.step({m.cell(point, text)});
            require(m.memory().success == value && m.memory(power).success == (value != 0) &&
                    m.memory(point).success == (value != 0), command.data());
        };
        run(3, "kill @e[type=cow,sort=nearest,limit=1]", 1);
        const auto dead = m.strict->entity(level, {1});
        require(dead && !dead->animal_health() && dead->animal().injury.death_time == 1 &&
                m.strict->entity(level, {2})->animal_health(), "only the closer cow is dying");
        m.save();
        run(4, "execute if entity @e[type=!player]", 1);
        run(5, "kill @e", 2);
        require(m.strict->player(alice)->avatar->living.dead, "one player and one remaining cow");
        run(6, "kill @e[type=cow]", 0);
        m.save();
        for (int tick = 0; tick < 16; ++tick) m.step();
        require(!m.strict->entity(level, {1}) && m.strict->entity(level, {2}), "separate removal deadlines");
        m.step();
        m.step();
        require(!m.strict->entity(level, {2}), "death time twenty after recovery");
    }
}


CIRCUIT_TEST("command effects count visible changes and preserve weaker hidden layers on nonplayers") {
    for (auto id : versions) {
        Machine m(id);
        constexpr auto level = DimensionId::overworld;
        m.step({m.cell(start, "command_block"), m.cell(power, "command_block"),
                SpawnAnimal{.species = AnimalSpecies::cow, .position = {5.5, 8., 3.5}},
                SpawnAnimal{.species = AnimalSpecies::cow, .position = {8.5, 8., 3.5}}});
        const auto run = [&](int x, std::string_view command, int value) {
            const BlockPos point{x, 8, 2};
            const auto text = std::format(R"(command_block{{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run {}"}})", command);
            m.step({m.cell(point, text)});
            require(m.memory().success == value && m.memory(power).success == (value != 0) &&
                    m.memory(point).success == (value != 0), command.data());
        };
        run(3, "effect give @e[type=cow] speed 50 0 true", 2);
        run(4, "effect give @e[type=cow] speed 3 2 true", 2);
        run(5, "effect give @e[type=cow] speed 10 1 true", 0);
        m.save();
        const auto actor = m.strict->entity(level, {1});
        require(actor && actor->animal_effects().size() == 1, "one effect with multiple layers");
        const auto& stack = actor->animal_effects().front().levels;
        require(stack.size() == 3 && stack[0].amplifier == 2 && stack[1].amplifier == 1 &&
                stack[2].amplifier == 0 && !stack[0].particles, "hidden layers survive a zero result and a restore");
        run(6, "effect give @e[type=cow] speed 2 2 false", 2);
        run(7, "effect clear @e[type=cow] speed", 2);
        run(8, "effect clear @e[type=cow] speed", 0);
        run(9, "effect give @n[type=cow] glowing infinite", 1);
        run(10, "effect clear @e", 1);
        m.save();
    }
}

CIRCUIT_TEST("team-only checkpoint keeps a cow selected by identity across commands") {
    for (auto id : versions) {
        Machine m(id);
        m.step({m.cell(start, "command_block"), m.cell(power, "command_block"),
                SpawnAnimal{.species = AnimalSpecies::cow, .position = {5.5, 8., 3.5}},
                SpawnAnimal{.species = AnimalSpecies::cow, .position = {8.5, 8., 3.5}}});
        const auto run = [&](int x, std::string_view command, int value, bool success) {
            const BlockPos point{x, 8, 2};
            const auto text = std::format(R"(command_block{{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run {}"}})", command);
            m.step({m.cell(point, text)});
            require(m.memory().success == value && m.memory(power).success == success &&
                    m.memory(point).success == success, command.data());
        };
        run(3, "team add amber", 1, true);
        run(4, "team join amber @e[type=cow,limit=1]", 1, true);
        run(5, "team list amber", 1, true);
        m.save();
        run(6, "team join amber @e[type=cow,team=!amber]", 1, true);
        run(7, "team list amber", 2, true);
        run(8, "team empty amber", 2, true);
        run(9, "team empty amber", 0, false);
        run(10, "team remove amber", 0, true);
    }
}

CIRCUIT_TEST("command blocks prime triggers, filter previous results and publish automatic player criteria") {
    for (auto id : versions) {
        Machine m(id);
        m.step({PlayerPresence{alice, {2.5, 7., 3.5}}, PlayerMode{alice, 1}, BindPlayerName{alice, "Alice"},
                m.cell(start, "command_block"), m.cell(power, "command_block")});
        const auto run = [&](int x, std::string_view command, int value, bool success) {
            const BlockPos point{x, 8, 2};
            const auto text = std::format(R"(command_block{{auto:1b,Command:"execute store result block 2 7 2 SuccessCount int 1 store success block 2 7 1 SuccessCount int 1 run {}"}})", command);
            m.step({m.cell(point, text)});
            require(m.memory().success == value && m.memory(power).success == success, command.data());
        };
        run(3, "scoreboard objectives add use trigger", 1, true);
        run(4, "scoreboard players enable @a use", 1, true);
        run(5, "scoreboard players enable @a use", 0, false);
        m.save();
        run(6, "execute as Alice run trigger use add 7", 7, true);
        run(7, "execute as Alice run trigger use", 0, false);
        run(8, "scoreboard objectives add points xp", 2, true);
        run(9, "scoreboard objectives add rank level", 3, true);
        run(10, "experience add Alice 19 points", 1, true);
        m.save();
        run(11, "scoreboard players get Alice points", 19, true);
        run(12, "scoreboard players get Alice rank", 2, true);
        run(13, "scoreboard players set Alice points 7", 0, false);
    }
}

// tests/fixtures/commands/output-*.txt: "[cb: Set the time to 1002]" in gray
// italics, unless commandBlockOutput or sendCommandFeedback is off.
CIRCUIT_TEST("operators read the changes a command block reports under its name") {
    constexpr BlockPos far{5, 8, 2};
    for (auto id : versions) {
        const auto lines = [](Machine& m) {
            std::vector<std::string> out;
            for (const auto& message : m.strict->block_effects().messages) {
                if (!message.operators) continue;
                require(message.broadcast, "an operator line goes to every operator");
                circuit::protocol::Reader in(message.packet);
                (void)in.varint();
                const auto tag = circuit::protocol::nbt::read_network(in);
                require(tag && tag->find("color")->text() == "gray" && tag->find("translate")->text() == "chat.type.admin", "admin line");
                const auto& with = *tag->find("with");
                const auto name = with.items()[0].type() == circuit::protocol::nbt::TagType::string ? with.items()[0].text()
                                : with.items()[0].find("") ? with.items()[0].find("")->text()
                                                              : with.items()[0].find("text")->text();
                out.push_back(std::string(name) + " " + std::string(with.items()[1].find("translate")->text()));
            }
            return out;
        };
        Machine m(id);
        const auto named = std::string(id).contains("1.21.4") ? R"('"cb"')" : R"("cb")";
        m.step({m.cell(start, std::format(R"(command_block{{auto:1b,Command:"time set 1002",CustomName:{}}})", named))});
        require(lines(m) == std::vector<std::string>{"cb commands.time.set"}, "named block");
        const auto output = host::command_block_data(m.memory(), m.bundle.protocol, start);
        // The order of tests/fixtures/commands/output-1.21.4.txt.
        const auto* kept = output.find("LastOutput");
        require(kept && (m.bundle.protocol == 772
                    ? kept->find("extra")->items()[0].find("translate")->text() == "commands.time.set"
                    : kept->text() == R"({"text":"","extra":[{"translate":"commands.time.set","with":[1002]}]})"),
                "the block keeps the message, without the wall clock");
        m.step({m.cell(link, R"(command_block{auto:1b,Command:"setblock ~ ~1 ~ stone"})")});
        const auto placed = lines(m);
        require(placed == std::vector<std::string>{"@ commands.setblock.success"},
                "unnamed block: " + (placed.empty() ? "nothing" : placed.front()) + " " + std::to_string(m.memory(link).success));
        m.step({m.cell(tail, R"(command_block{auto:1b,Command:"setblock ~ ~1 ~ nonsense"})")});
        require(lines(m).empty(), "a failure is not reported");
        for (const auto* rule : {"commandBlockOutput", "sendCommandFeedback"}) {
            m.step({SetGameRule{rule, 0}, m.cell(far, R"(command_block{auto:1b,Command:"time set 5"})")});
            require(lines(m).empty(), rule);
            m.step({SetGameRule{rule, 1}, m.cell(far, "air")});
        }
    }
}
} // namespace

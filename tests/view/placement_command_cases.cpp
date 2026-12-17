// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("block commands use the recorded placement path only under player rules") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            Host h(version, rules, nullptr, 1, true);
            h.join();
            h.tick();
            h.command("setblock 3 5 2 minecraft:observer[facing=north,powered=false]");
            h.command("fill ~5 5 5 ~4 5 5 stone");
            h.command("setblock 6 5 2 observer");
            h.command("fill 7 5 2 7 5 2 redstone_lamp");
            h.sessions.process(h.network, h.out, *h.engine);
            auto commands = h.queue.drain();
            const bool active = rules == player_rules;
            require(commands.size() == (active ? 5u : 3u), "legacy commands require the original explicit states");
            const auto check = [&](int i, BlockPos pos, BlockState state) {
                const auto* entry = std::get_if<SetBlock>(&commands[i].body);
                require(commands[i].dimension == level && entry && *entry == SetBlock{pos, state.raw(), {}, active},
                        "declared placement identity and box traversal");
            };
            check(0, {3, 5, 2}, blocks::observer(Direction::north));
            check(1, {4, 5, 5}, blocks::stone());
            check(2, {5, 5, 5}, blocks::stone());
            if (active) {
                check(3, {6, 5, 2}, blocks::observer(Direction::south));
                check(4, {7, 5, 2}, blocks::lamp());
            }
        }
    }
}

CIRCUIT_TEST("block commands admit the chunk ticking controls with a retracted upward piston") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            Host h(version, rules, nullptr, 1, true);
            h.join();
            h.tick();
            h.command("fill 50 -61 4 62 -61 12 minecraft:stone");
            h.command("setblock 56 -60 6 minecraft:redstone_lamp");
            h.command("setblock 56 -60 9 minecraft:piston[facing=up]");
            h.command("setblock 59 -61 6 minecraft:farmland[moisture=7]");
            h.command("setblock 59 -60 6 minecraft:wheat[age=0]");
            h.command("setblock 55 -60 6 minecraft:redstone_block");
            h.command("setblock 55 -60 9 minecraft:redstone_block");
            h.command("setblock 55 -60 6 minecraft:air");
            h.sessions.process(h.network, h.out, *h.engine);
            const auto writes = h.queue.drain();
            const bool placement = rules == player_rules;
            require(writes.size() == (placement ? 124u : 122u), "box and all supported block commands");
            std::size_t index = 0;
            const auto check = [&](BlockPos pos, BlockState state) {
                const auto& write = std::get<SetBlock>(writes.at(index++).body);
                require(write == SetBlock{pos, state.raw(), {}, placement}, "placement, position and exact state");
            };
            for (int z = 4; z <= 12; ++z)
                for (int x = 50; x <= 62; ++x) check({x, -61, z}, blocks::stone());
            if (placement) {
                check({56, -60, 6}, blocks::lamp());
                check({56, -60, 9}, blocks::piston(Direction::up));
            }
            const auto soil = BlockState::decode(std::get<SetBlock>(writes.at(index).body).state).value();
            require(gameplay::block_notation(soil) == "minecraft:farmland[moisture=7]", "fully hydrated farmland");
            check({59, -61, 6}, soil);
            check({59, -60, 6}, blocks::wheat());
            check({55, -60, 6}, blocks::redstone_block());
            check({55, -60, 9}, blocks::redstone_block());
            check({55, -60, 6}, blocks::air());
        }
    }
}

CIRCUIT_TEST("command placement validates observer properties, permissions and complete admission before a tick") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool enabled : {false, true}) {
            Host h(version, player_rules, nullptr, 1, enabled);
            h.join();
            h.tick();
            const auto first = h.queue.next_admission();
            h.queue = CommandQueue(2, first);
            for (auto bad : {"setblock 4 5 2 observer[powered=yes]", "setblock 4 5 2 observer[facing=east,facing=up]",
                             "setblock 4 5 2 observer[facing=sideways]", "setblock 4 5 2 observer[powered=false,]",
                             "setblock 4 5 2 observer[lit=false]", "fill 4 5 2 6 5 2 redstone_lamp[lit=1]",
                             "setblock 4 5 2 observer strict", "fill 4 5 2 6 5 2 observer replace",
                             "setblock 4 5 2 piston[facing=up,extended=yes]", "setblock 4 5 2 piston",
                             "setblock 4 5 2 piston[facing=sideways]", "setblock 4 5 2 piston[extended=false]",
                             "setblock 4 5 2 sticky_piston[facing=up]", "setblock 4 5 2 observer{}", "setblock 4 5 2 observer[]"})
                h.command(bad);
            h.sessions.process(h.network, h.out, *h.engine);
            require(!h.queue.size() && h.queue.next_admission() == first, "invalid inputs consume no admissions");
            h.command("setblock 4 5 2 observer[facing=up]");
            h.command("fill 4 5 2 6 5 2 observer");
            h.sessions.process(h.network, h.out, *h.engine);
            const auto writes = h.queue.drain();
            if (!enabled) {
                require(writes.empty() && h.queue.next_admission() == first, "local commands disabled");
                continue;
            }
            require(writes.size() == 1 && writes[0].admission == first &&
                    std::get<SetBlock>(writes[0].body) == SetBlock{{4, 5, 2}, blocks::observer(Direction::up).raw(), {}, true},
                    "full queue rolls back the partial fill while retaining the preceding write");
        }
    }
}

CIRCUIT_TEST("setblock and fill share observed pulses without changing direct observer writes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command("setblock 3 5 1 redstone_lamp");
        h.command("fill 9 5 1 9 5 1 minecraft:redstone_lamp");
        h.tick();
        for (int repeat = 0; repeat < 2; ++repeat) {
            h.command("setblock 3 5 2 minecraft:observer");
            h.command("fill 9 5 2 9 5 2 observer[facing=south]");
            if (!repeat) h.command("setblock 12 5 6 observer[powered=true]");
            h.tick({place({5, 5, 6}, blocks::observer(Direction::south))});
            for (int step = 1; step <= 8; ++step) {
                if (step > 1) h.tick();
                for (int x : {3, 9}) {
                    require(h.engine->block(level, {x, 5, 2}).value() ==
                            blocks::observer(Direction::south, step == 2 || step == 3), "observer pulse");
                    require(h.engine->block(level, {x, 5, 1}).value() == blocks::lamp(step >= 2 && step < 8),
                            "delayed lamp release");
                }
                for (int x : {5, 12})
                    require(h.engine->block(level, {x, 5, 6}).value() == blocks::observer(Direction::south),
                            "direct placement and a fresh powered observer stay off");
            }
        }
    }
}

} // namespace
} // namespace circuit::test::avatar

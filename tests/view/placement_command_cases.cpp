// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/evidence/content.hpp>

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
                const auto* entry = contracts::get_if<SetBlock>(&commands[i].body);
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
                const auto& write = contracts::get<SetBlock>(writes.at(index++).body);
                require(write == SetBlock{pos, state.raw(), {}, placement}, "placement, position and exact state");
            };
            for (int z = 4; z <= 12; ++z)
                for (int x = 50; x <= 62; ++x) check({x, -61, z}, blocks::stone());
            if (placement) {
                check({56, -60, 6}, blocks::lamp());
                check({56, -60, 9}, blocks::piston(Direction::up));
            }
            const auto soil = BlockState::decode(contracts::get<SetBlock>(writes.at(index).body).state).value();
            require(gameplay::block_notation(soil) == "minecraft:farmland[moisture=7]", "fully hydrated farmland");
            check({59, -61, 6}, soil);
            check({59, -60, 6}, blocks::wheat());
            check({55, -60, 6}, blocks::redstone_block());
            check({55, -60, 9}, blocks::redstone_block());
            check({55, -60, 6}, blocks::air());
        }
    }
}

CIRCUIT_TEST("block commands complete only omitted placement properties under player rules") {
    struct Example {
        BlockState base;
        std::string_view abbreviated{};
        BlockState specified{};
    };
    constexpr Example examples[]{
        {blocks::chest(), "chest[facing=east]", blocks::chest(Direction::east)},
        {blocks::comparator(Direction::south), "comparator[facing=east]", blocks::comparator(Direction::west)},
        {blocks::hopper(), "hopper[facing=east]", blocks::hopper(Direction::east)},
        {blocks::lever(false, Direction::north, blocks::LeverFace::wall), "lever[face=floor]", blocks::lever()},
        {blocks::observer(Direction::south), "observer[facing=east]", blocks::observer(Direction::east)},
        {blocks::piston(Direction::north), "piston[facing=east]", blocks::piston(Direction::east)},
        {blocks::lamp()},
        {blocks::wire(), "redstone_wire[power=0]", blocks::wire()},
        {blocks::repeater(Direction::south), "repeater[delay=3]", blocks::repeater(Direction::south, 3)},
        {blocks::piston(Direction::north, true), "sticky_piston[facing=east]", blocks::piston(Direction::east, true)},
        {blocks::chest(Direction::north, blocks::ChestType::single, true), "trapped_chest[facing=east]",
         blocks::chest(Direction::east, blocks::ChestType::single, true)},
        {blocks::water_source()},
        {blocks::wheat()},
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            Host h(version, rules, nullptr, 1, true);
            h.join();
            h.tick();
            const auto& mapping = *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release);
            const bool active = rules == player_rules;
            const auto check = [&](bool fill, std::string_view input, BlockState expected, bool accepted_before) {
                const auto first = h.queue.next_admission();
                h.command(std::string(fill ? "fill 4 5 2 4 5 2 " : "setblock 4 5 2 ") + std::string(input));
                h.sessions.process(h.network, h.out, *h.engine);
                const auto writes = h.queue.drain();
                if (!active && !accepted_before) {
                    require(writes.empty() && h.queue.next_admission() == first, input);
                    return;
                }
                require(writes.size() == 1 && writes.front().admission == first && writes.front().dimension == level &&
                        contracts::get<SetBlock>(writes.front().body) == SetBlock{{4, 5, 2}, expected.raw(), {}, active}, input);
            };
            for (const auto& row : examples) {
                const auto full = mapping.notation(row.base);
                const auto name = full.substr(0, full.find('['));
                require(!mapping.block(name), "command defaults must not change the trace grammar");
                check(false, full, row.base, true);
                check(false, name, row.base, false);
                check(true, full, row.base, true);
                check(true, name.substr(std::string_view("minecraft:").size()), row.base, false);
                if (row.abbreviated.empty()) continue;
                // The trace mapping already supplies omitted sides for dust with explicit power.
                const bool legacy = row.abbreviated == "redstone_wire[power=0]";
                require(mapping.block("minecraft:" + std::string(row.abbreviated)).has_value() == legacy, row.abbreviated);
                check(false, mapping.notation(row.specified), row.specified, true);
                check(false, row.abbreviated, row.specified, legacy);
            }
            check(true, "chest[waterlogged=true,facing=east]", blocks::chest(Direction::east).with_flag(true), false);
            check(false, "repeater[powered=true,delay=4]", blocks::repeater(Direction::south, 4, true), false);
            check(true, "sticky_piston[extended=true]", blocks::piston(Direction::north, true).with_flag(true), false);
        }
    }
}

CIRCUIT_TEST("block commands preserve versioned registry defaults and reject foreign properties") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            Host h(version, rules, nullptr, 1, true);
            h.join();
            h.tick();
            const bool current = h.bundle.protocol == 772;
            const auto& mapping = *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release);
            const auto check = [&](std::string_view input, std::string_view expected) {
                const auto first = h.queue.next_admission();
                h.command(std::string("setblock 4 5 2 ") + std::string(input));
                h.sessions.process(h.network, h.out, *h.engine);
                const auto writes = h.queue.drain();
                if (expected.empty()) {
                    require(writes.empty() && h.queue.next_admission() == first, input);
                    return;
                }
                const auto state = mapping.block(expected);
                require(state && mapping.notation(*state) == expected && writes.size() == 1 &&
                        writes[0].admission == first &&
                        contracts::get<SetBlock>(writes[0].body) == SetBlock{{4, 5, 2}, state->raw(), {}, rules == player_rules}, input);
            };
            check("creaking_heart[axis=x]", current ? "minecraft:creaking_heart[axis=x,creaking_heart_state=uprooted,natural=false]"
                                                     : "minecraft:creaking_heart[active=false,axis=x,natural=false]");
            check(current ? "creaking_heart[active=false]" : "creaking_heart[creaking_heart_state=uprooted]", {});
            check("dried_ghast", current ? "minecraft:dried_ghast[facing=north,hydration=0,waterlogged=false]" : "");
            check("end_portal_frame", "minecraft:end_portal_frame[eye=false,facing=north]");
            check("end_portal_frame[facing=west,eye=true]", "minecraft:end_portal_frame[eye=true,facing=west]");
            check("end_portal_frame[eye=true]", "minecraft:end_portal_frame[eye=true,facing=north]");
            check("end_portal_frame[facing=up]", {});
            check("end_portal", "minecraft:end_portal");
            check("end_portal[eye=true]", {});
            // Keep the accepted short-arm default, but no new defaults for transient piston parts.
            check("piston_head[type=sticky,facing=north]", "minecraft:piston_head[facing=north,short=false,type=sticky]");
            check("moving_piston[type=normal,facing=up]", "minecraft:moving_piston[facing=up,type=normal]");
            check("piston_head[type=normal]", {});
            check("moving_piston[type=sticky]", {});
        }
    }
}

CIRCUIT_TEST("block commands preserve permission, legacy piston spelling and atomic fill admission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            for (bool enabled : {false, true}) {
                Host h(version, rules, nullptr, 1, enabled);
                h.join();
                h.tick();
                const auto first = h.queue.next_admission();
                h.command("setblock 4 5 2 piston");
                h.command("setblock 4 5 2 piston[extended=false]");
                h.command("setblock 4 5 2 sticky_piston[facing=up]");
                h.command("fill 5 5 2 6 5 2 hopper");
                h.sessions.process(h.network, h.out, *h.engine);
                const auto writes = h.queue.drain();
                if (!enabled || rules == identity_rules) {
                    require(writes.empty() && h.queue.next_admission() == first, "short forms need placement rules and permission");
                    continue;
                }
                const auto north = blocks::piston(Direction::north).raw(), up = blocks::piston(Direction::up, true).raw();
                require(writes.size() == 5 && contracts::get<SetBlock>(writes[0].body) == SetBlock{{4, 5, 2}, north, {}, true} &&
                        contracts::get<SetBlock>(writes[1].body) == SetBlock{{4, 5, 2}, north, {}, true} &&
                        contracts::get<SetBlock>(writes[2].body) == SetBlock{{4, 5, 2}, up, {}, true},
                        "omitted facing or extension uses the default");
                for (int i = 0; i < 2; ++i)
                    require(contracts::get<SetBlock>(writes[3 + i].body) == SetBlock{{5 + i, 5, 2}, blocks::hopper().raw(), {}, true},
                            "fill applies the same resolved hopper to every cell");
                h.queue = CommandQueue(2, h.queue.next_admission());
                h.command("setblock 4 5 2 piston");
                h.command("fill 5 5 2 6 5 2 hopper");
                h.sessions.process(h.network, h.out, *h.engine);
                const auto retained = h.queue.drain();
                require(retained.size() == 1 && retained.front().admission == first + 5 &&
                        contracts::get<SetBlock>(retained.front().body) == SetBlock{{4, 5, 2}, north, {}, true},
                        "a saturated queue rolls back the entire abbreviated fill and preserves the earlier write");
            }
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
                             "setblock 4 5 2 piston[facing=up,extended=yes]", "setblock 4 5 2 piston[facing=sideways]",
                             "setblock 4 5 2 observer{}", "setblock 4 5 2 observer[]", "setblock 4 5 2 chest[facing=up]",
                             "fill 4 5 2 4 5 2 chest[facing=north,facing=east]", "setblock 4 5 2 trapped_chest[type=missing]",
                             "fill 4 5 2 4 5 2 repeater[delay=0]", "setblock 4 5 2 piston[extended=maybe]",
                             "fill 4 5 2 4 5 2 hopper[facing=up]", "setblock 4 5 2 redstone_wire[power=18]",
                             "fill 4 5 2 4 5 2 wheat[age=9]", "setblock 4 5 2 lever[foo=on]",
                             "fill 4 5 2 4 5 2 sticky_piston[facing=bad]", "setblock 4 5 2 water[level=16]",
                             "fill 4 5 2 4 5 2 comparator[mode=wrong]", "setblock 4 5 2 unknown_block",
                             "setblock 4 5 2 moving_piston", "setblock 4 5 2 piston_head", "setblock 4 5 2 piston_head[facing=east]",
                             "setblock 4 5 2 moving_piston[facing=west]", "fill 4 5 2 4 5 2 foreign:piston"})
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
                    contracts::get<SetBlock>(writes[0].body) == SetBlock{{4, 5, 2}, blocks::observer(Direction::up).raw(), {}, true},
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

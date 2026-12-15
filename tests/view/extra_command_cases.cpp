// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/gameplay/effects.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("loopback block commands admit full boxes in order and reject invalid coordinates and excessive volume") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto& mapping = *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release);
        const auto at = [&](int x) { return h.engine->block(level, {x, 0, 2}).value(); };
        const auto air = at(1);
        for (auto bad : {"fill 1 0 2 1 0 40000 stone", "fill 1 0 2 1 2049 2 stone",
                         "setblock 1oops 0 2 stone", "setblock 1 0 2 minecraft:missing",
                         "setblock 1 ~2147483647 2 stone", "setblock 1 0 2 stone extra"})
            h.command(bad);
        h.tick();
        require(at(1) == air, "no part of an invalid command changes the world");
        h.command("fill 3 0 2 1 0 2 minecraft:stone");
        h.command("setblock ~2 ~ ~2 glass");
        h.tick();
        require(at(1) == mapping.block("minecraft:stone").value() && at(3) == at(1) &&
                at(2) == mapping.block("minecraft:glass").value(), "ordered writes and relative position");
        h.command("summon experience_orb 5.5 0 2.5 {Value:3,Motion:[0.0d,0.0d,0.0d],Count:4}");
        h.tick();
        const auto dump = h.engine->dump();
        require(dump.overworld().entities.size() == 1 &&
                dump.overworld().entities.front().kind == EntityKind::experience_orb, "summoned orb");
    }
}

CIRCUIT_TEST("loopback experience publishes level-only changes and validates units and targets") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto xp = h.packet("set_experience");
        h.selected({xp});
        h.command("xp set Alice -1 levels");
        h.command("xp set Other 7 levels");
        h.command("xp add @s 2 bars");
        h.tick();
        require(h.engine->player(player)->xp_level == 0 && h.selected({xp}).empty(), "bad experience commands");
        h.command("experience add @s 7 levels");
        h.tick();
        require(h.engine->player(player)->xp_level == 7 &&
                h.selected({xp}) == std::vector<Bytes>{h.wire.set_experience(0, 7, 0)}, "level only");
        h.command("xp add Alice -2 levels");
        h.tick();
        require(h.engine->player(player)->xp_level == 5 &&
                h.selected({xp}) == std::vector<Bytes>{h.wire.set_experience(0, 5, 0)}, "negative increment");
    }
}

CIRCUIT_TEST("loopback effect commands keep rule order and clear lingering levels on each protocol") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command("effect give Alice speed 0");
        h.command("effect give nobody speed 1");
        h.command("effect give Alice speed 20 256");
        h.command("effect give Alice minecraft:none 3");
        h.tick();
        require(h.engine->player(player)->avatar->living.effects.empty(), "invalid arguments");
        h.command("effect give @s minecraft:speed infinite 1 true");
        h.tick();
        const auto state = h.engine->player(player)->avatar->living;
        require(state.effects.size() == 1 && state.effects.front().id == effects::id("speed").value() &&
                state.effects.front().levels.front() == effects::Level{1, -1, false, false, false}, "hidden indefinite speed");
        h.command("effect give @a haste 30");
        h.command("effect clear @s");
        h.tick();
        require(h.engine->player(player)->avatar->living.effects.empty(), "clear includes effects admitted earlier this tick");
        h.command("kill Alice");
        h.tick();
        require(h.engine->player(player)->avatar->living.dead && h.sessions.size() == 1, "creative death");
    }
}
} // namespace
} // namespace circuit::test::avatar

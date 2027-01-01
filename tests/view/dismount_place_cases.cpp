// SPDX-License-Identifier: AGPL-3.0-only
// Where a player ends who gets off a mount beside walls, slabs, lava and a low
// ceiling, as both official servers put them (probe vehicles/exits).
#include "advancement_trial.hpp"
#include <cmath>
#include <sstream>

namespace circuit::test::avatar {

CIRCUIT_TEST("a player gets off a mount where the official servers put them down") {
    const Probes empty(std::map<std::string, std::pair<std::string, std::string>>{});
    for (const std::string version : {"1.21.4", "1.21.8"}) {
        std::ifstream recorded(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/vehicles/exits-" + version + ".tsv");
        require(recorded.good(), "the recording is there");
        auto t = Trial::open(("java-" + version).c_str(), empty);
        if (!t) continue;
        t->run("gamerule doMobSpawning false");
        t->run("gamemode creative"); // the lava of some places would kill the player
        std::string line, differ;
        int places{};
        while (std::getline(recorded, line)) {
            if (line.starts_with('#')) continue;
            std::istringstream fields(line);
            std::string kind, around;
            std::getline(fields, kind, '\t');
            std::getline(fields, around, '\t');
            Vec3 want;
            fields >> want.x >> want.y >> want.z;
            want.y += 64.; // the recording stood on a floor at -60
            // A command on an entity waits for what the last one did.
            const auto act = [&](const std::string& command) {
                t->run(command);
                t->arrive();
            };
            act("kill @e[type=!player]");
            t->ticks(21);
            act("fill 4 4 4 12 10 12 air");
            act("fill 4 3 4 12 3 12 stone");
            act(std::format("summon {} 8.5 4 8.5 {{NoAI:1b,Tame:1b,Rotation:[0f,0f],Tags:[mount]}}", kind));
            act("ride @s mount @e[tag=mount,limit=1]");
            t->ticks(2);
            const auto space = around.rfind(' ');
            if (space != std::string::npos) {
                const auto block = around.substr(0, space);
                const auto low = block == "ceiling" ? 5 : 4, high = block == "ceiling" ? 5 : block == "wall" ? 8 : 4;
                const auto state = block == "ceiling" || block == "wall" ? "stone" : block;
                // Few commands, since lava would kill a horse.
                const auto fill = [&](int x0, int z0, int x1, int z1) {
                    act(std::format("fill {} {} {} {} {} {} {}", 8 + x0, low, 8 + z0, 8 + x1, high, 8 + z1, state));
                };
                if (around.ends_with(" one")) {
                    const int x = kind == "strider" ? 0 : -1, z = kind == "strider" ? 1 : 0;
                    fill(x, z, x, z);
                } else {
                    fill(-2, -2, 2, -1);
                    fill(-2, 1, 2, 2);
                    fill(-2, 0, -1, 0);
                    fill(1, 0, 2, 0);
                }
            }
            t->said();
            act("ride @s dismount");
            const auto said = t->said();
            const auto have = t->h->engine->player(player)->avatar->position;
            if (std::abs(have.x - want.x) > 1e-9 || std::abs(have.y - want.y) > 1e-9 || std::abs(have.z - want.z) > 1e-9)
                differ += std::format("\n{} {}: {} {} {} instead of {} {} {}: {}", kind, around, have.x, have.y, have.z, want.x, want.y, want.z, said);
            ++places;
        }
        require(differ.empty() && places == 36, std::format("{}, {} places{}", version, places, differ));
    }
}

} // namespace circuit::test::avatar

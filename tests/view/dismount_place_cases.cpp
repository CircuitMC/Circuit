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
            t->run("kill @e[type=!player]");
            t->ticks(21);
            t->run("fill 4 4 4 12 10 12 air");
            t->run("fill 4 3 4 12 3 12 stone");
            t->run(std::format("summon {} 8.5 4 8.5 {{NoAI:1b,Tame:1b,Rotation:[0f,0f],Tags:[mount]}}", kind));
            t->run("ride @s mount @e[tag=mount,limit=1]");
            t->ticks(2);
            const auto space = around.rfind(' ');
            if (space != std::string::npos) {
                const auto block = around.substr(0, space);
                const auto low = block == "ceiling" ? 5 : 4, high = block == "ceiling" ? 5 : block == "wall" ? 8 : 4;
                const auto state = block == "ceiling" || block == "wall" ? "stone" : block;
                for (int x = -2; x <= 2; ++x) for (int z = -2; z <= 2; ++z) {
                    const bool first = kind == "strider" ? !x && z == 1 : x == -1 && !z;
                    if (around.ends_with(" one") ? !first : !x && !z) continue;
                    // All in the tick that the player gets off in: lava would kill a horse.
                    t->h->command(std::format("fill {} {} {} {} {} {} {}", 8 + x, low, 8 + z, 8 + x, high, 8 + z, state));
                }
            }
            t->run("ride @s dismount");
            const auto have = t->h->engine->player(player)->avatar->position;
            if (std::abs(have.x - want.x) > 1e-9 || std::abs(have.y - want.y) > 1e-9 || std::abs(have.z - want.z) > 1e-9)
                differ += std::format("\n{} {}: {} {} {} instead of {} {} {}", kind, around, have.x, have.y, have.z, want.x, want.y, want.z);
            ++places;
        }
        require(differ.empty() && places == 36, std::format("{}, {} places{}", version, places, differ));
    }
}

} // namespace circuit::test::avatar

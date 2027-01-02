// SPDX-License-Identifier: AGPL-3.0-only
#include "dimension_fixture.hpp"
#include "live_world.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::live;
using circuit::test::avatar::player;
using Probe = circuit::view::SessionViewProbe;

CIRCUIT_TEST("a recipe book stays in memory only until the player has left and the world holds it") {
    for (const auto* version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Live s(version, jar);
        s.turn();
        const auto uuid = circuit::protocol::Uuid{player.hi, player.lo};
        const auto done = [&] { return Probe::books(*s.sessions).at(uuid).done; };
        const auto before = done().size();
        s.command("advancement grant @s only minecraft:story/root");
        s.turn();
        s.turn();
        const auto granted = Probe::books(*s.sessions).at(uuid);
        require(granted.done.size() == before + 1, "granted: " + s.replies());

        // The change of the last turn is still on its way when the player leaves.
        s.command("advancement grant @s only minecraft:story/mine_stone");
        s.network->leave(s.id);
        s.turn();
        for (int i = 0; i < 4; ++i) s.turn();
        require(Probe::books(*s.sessions).empty(), "no book is kept for a player who left");

        s.id = s.join(player, "Alice");
        s.read = 0;
        s.turn();
        require(done().size() == before + 2 && Probe::books(*s.sessions).at(uuid).known == granted.known, "the book returns whole");

        // Many visitors leave nothing behind.
        for (std::uint64_t n = 1; n <= 20; ++n) {
            const auto id = s.join({0x77, n}, "Guest" + std::to_string(n));
            s.turn();
            s.network->leave(id);
            s.turn();
        }
        for (int i = 0; i < 4; ++i) s.turn();
        require(Probe::books(*s.sessions).size() == 1 && s.here(), "only the player who is here");
    }
}
} // namespace

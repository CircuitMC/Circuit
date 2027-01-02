// SPDX-License-Identifier: AGPL-3.0-only
// A large player reaches what lies farther away (survival/orbs, "a large player").
#include "avatar_fixture.hpp"
#include <format>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("the scale of a player widens the box that picks up orbs") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) for (const bool large : {false, true}) {
        Host before(version, portal_rules);
        before.join();
        for (int i = 0; i < 5; ++i) before.tick();
        auto state = before.engine->dump();
        for (auto& inventory : state.players)
            if (large && inventory.player == player) inventory.avatar->living.attributes = *SavedAttributes{}.with_base(AttributeKey::scale, 3.);
        Host h(version, portal_rules, &state);
        h.join();
        for (int i = 0; i < 5; ++i) h.tick();
        require(gameplay::player::scale(h.engine->player(player)->avatar->living) == (large ? 3.f : 1.f), "the size is kept");
        h.tick({SummonEntity{"minecraft:experience_orb", {2.6, .2, .5}, {}, 80, 0, 5, 1, 0}});
        for (int i = 0; i < 3; ++i) h.tick();
        require(h.engine->player(player)->xp_total == (large ? 5 : 0), std::format("{} {}", version, large ? "within reach" : "too far"));
    }
}

} // namespace
} // namespace circuit::test::avatar

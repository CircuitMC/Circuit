// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/farm_heads.hpp"
#include "scene_fixture.hpp"

// Where idle farm animals look (creatures/glances and creatures/idlers).
namespace circuit::test::scene {
namespace {
struct Looks { int turns{}, glances{}, longest{}, shortest{1000}; float fastest{}; };

Looks watch(double away, int turns) {
    Entity cow(EntityKind::cow);
    cow.position = {.5, 64, .5};
    cow.on_ground = true;
    Looks out;
    for (std::uint64_t animal = 1; animal <= 12; ++animal) {
        cow.assign_spawn_id({animal});
        cow.uuid = {5, animal * 7919};
        view::FarmHead head;
        int run{};
        for (int t = 1; t <= turns; ++t) {
            cow.last_tick = static_cast<Tick>(t);
            const Vec3 eyes{.5 + away, 65.62, .5};
            const float before = head.yaw;
            head.turn(cow, 1.3, away <= 6 ? &eyes : nullptr, false);
            out.fastest = std::max(out.fastest, std::abs(view::FarmHead::apart(before, head.yaw)));
            require(std::abs(view::FarmHead::apart(head.yaw, head.body)) <= 75.01f, "the neck turns by 75 degrees at most");
            if (head.pitch != 0) ++out.turns, ++run;
            else if (run) {
                ++out.glances;
                out.longest = std::max(out.longest, run);
                out.shortest = std::min(out.shortest, run);
                run = 0;
            }
        }
    }
    return out;
}

CIRCUIT_TEST("a standing farm animal looks at a player within six blocks for two to four seconds") {
    // Recorded: looks of 39 to 81 turns, one after another at times, and about
    // 90 turns between them.
    const auto near = watch(3., 20000), far = watch(7., 20000);
    const double share = near.turns / (12. * 20000);
    require(near.shortest >= 39 && near.glances > 1000 && share > .3 && share < .5,
            std::format("{} looks, {:.2f} of the time, {} to {} turns", near.glances, share, near.shortest, near.longest));
    require(near.fastest < 10.01f && far.fastest > 9.99f && !far.turns, "ten degrees a turn, and no look up or down from farther away");
}

CIRCUIT_TEST("a player sees a cow turn its head and look up at them") {
    for (auto version : releases) {
        Scene h(version);
        const auto at = h.engine->dump().players.front().avatar->position;
        h.run(std::format("summon cow {:.1f} {:.1f} {:.1f} {{PersistenceRequired:1b}}", at.x + 2.5, at.y, at.z));
        h.drain();
        int heads{};
        for (int i = 0; i < 600; ++i) {
            h.tick();
            heads += static_cast<int>(h.selected({h.packet("rotate_head")}).size());
        }
        require(heads > 20, std::format("{} turns of the head in thirty seconds", heads));
    }
}
} // namespace
} // namespace circuit::test::scene

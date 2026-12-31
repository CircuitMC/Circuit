// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("one ownerless wither skull wound reaches the player and the observer once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        const auto bob = h.network.connect(h.bundle.protocol);
        h.network.admit({bob, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.network.receive(bob->id(), h.play("move_player_pos_rot").f64(.5).f64(0).f64(4.5).f32(0).f32(0).u8(1).take());
        h.tick({SetDifficulty{0}}); // Isolate the contact from explosion damage.
        std::size_t read{};
        h.selected({});
        h.selected(bob->id(), read, {});

        SummonEntity skull{"minecraft:wither_skull", {4.5, 1., .5}, {-1., 0., 0.}};
        skull.projectile.emplace().directional.emplace().acceleration = .1;
        h.tick({skull});
        for (int i = 0; i < 6 && !std::ranges::count(h.engine->events(), TraceKind::skull_source, &TraceRecord::kind); ++i)
            h.tick();
        const auto& trace = h.engine->events();
        const auto source = std::ranges::find(trace, TraceKind::skull_source, &TraceRecord::kind);
        require(source != trace.end() && !source->a && trace.end() - source >= 2 &&
                source[1].kind == TraceKind::player_hurt && source[1].a == player.hi && source[1].b == player.lo &&
                std::ranges::count(trace, TraceKind::player_hurt, &TraceRecord::kind) == 1, "one direct wound");
        const std::vector types{h.packet("damage_event")};
        const auto self = h.selected(types);
        require(self.size() == 1 && h.selected(bob->id(), read, types) == self, "one damage event per recipient");
    }
}

} // namespace
} // namespace circuit::test::avatar

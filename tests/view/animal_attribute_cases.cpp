// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("animal movement effects publish exact attribute modifiers and restore the species base") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto kind : {EntityKind::cow, EntityKind::pig, EntityKind::sheep, EntityKind::chicken, EntityKind::endermite}) {
            Host start(game, portal_rules);
            start.tick({ticket(7, {}, 1), SetDifficulty{2}});
            auto state = start.engine->dump();
            auto& original = state.level(level).entities.emplace_back(kind);
            original.assign_spawn_id({state.next_entity_id++});
            original.uuid = {18, original.id.value};
            original.position = {4.5, 0, 3.5};
            original.seeded = true;
            if (kind != EntityKind::endermite) {
                original.animal().no_gravity = original.animal().timers.no_ai = true;
                if (kind == EntityKind::chicken) original.animal().timers.egg_lay_time = 6700;
            }
            require(original.set_splash_effects({{0, {{1, 5}, {0, 10}}}, {1, {{0, 14}}}, {7, {{2, 18}}}}),
                    "visible speed II over speed I, slowness I and jump boost III");
            Host h(game, portal_rules, &state, 1, false, {}, false, 2, false, engine_under_test());
            h.join();
            h.tick();
            const auto spawn_id = h.packet("add_entity");
            const auto attributes = h.packet("update_attributes");
            const auto login = h.selected({spawn_id, attributes});
            const auto spawn = std::ranges::find_if(login, [&](const auto& frame) {
                return protocol::open_packet(frame)->id == spawn_id;
            });
            require(spawn != login.end(), "one tracked target");
            const auto number = protocol::open_packet(*spawn)->fields.varint().value();
            const int speed = h.bundle.protocol == 769 ? 21 : 22;
            const int safe = h.bundle.protocol == 769 ? 23 : 24;
            const double base = kind == EntityKind::cow ? .2f : kind == EntityKind::sheep ? .23f : .25f;
            const auto expected = [&](int fast, bool slow, int jump) {
                protocol::Writer w;
                w.varint(attributes).varint(number).varint((fast >= 0) + (jump >= 0));
                if (fast >= 0) {
                    w.varint(speed).f64(base).varint((fast > 0) + slow);
                    if (fast) w.string("minecraft:effect.speed").f64(static_cast<double>(.2f) * fast).u8(2);
                    if (slow) w.string("minecraft:effect.slowness").f64(-.15f).u8(2);
                }
                if (jump >= 0) {
                    w.varint(safe).f64(3.).varint(jump != 0);
                    if (jump) w.string("minecraft:effect.jump_boost").f64(jump).u8(0);
                }
                return w.take();
            };
            const auto observed = [&](const auto& frames) {
                std::vector<Bytes> filtered;
                for (const auto& frame : frames) {
                    auto packet = protocol::open_packet(frame).value();
                    if (packet.id == attributes && packet.fields.varint().value() == number) filtered.push_back(frame);
                }
                return filtered;
            };
            require(observed(login) == std::vector<Bytes>{expected(2, true, 3)}, "one complete state for a new viewer");
            std::vector<Bytes> deltas;
            for (int i = 0; i < 20; ++i) {
                h.tick();
                for (auto& frame : observed(h.selected({attributes}))) deltas.push_back(std::move(frame));
            }
            require(deltas == std::vector{expected(1, true, -1), expected(0, true, -1),
                                          expected(0, false, -1), expected(-1, false, 0)},
                    "only changed attributes repeat, and the final resets remove every modifier");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar

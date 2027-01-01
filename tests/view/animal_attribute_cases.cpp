// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <circuit/gameplay/creature_attributes.hpp>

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

CIRCUIT_TEST("animal effect profile projects the two handedness and AI bits independently") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host start(game, portal_rules);
        start.tick({ticket(7, {}, 1)});
        auto state = start.engine->dump();
        for (int flags = 0; flags != 4; ++flags) {
            auto& e = state.level(level).entities.emplace_back(EntityKind::cow);
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {18, e.id.value};
            e.position = {2.5 + 2 * flags, 0, 3.5};
            const bool stopped = flags & 1;
            e.animal().no_gravity = e.animal().timers.no_ai = stopped;
            if (!stopped) e.animal().activity.origin = animal::CowOrigin::mobile;
            require(e.set_animal_traits({!stopped, false, (flags & 2) != 0, {}}), "matching farm animal origin");
        }
        Host h(game, portal_rules, &state, 1, false, {}, false, 2, false, runtime::strict_engine_factory());
        h.join();
        h.tick();
        const auto frames = h.selected({h.packet("add_entity"), h.packet("set_entity_data")});
        unsigned seen{};
        for (const auto& frame : frames) {
            auto packet = protocol::open_packet(frame).value();
            if (packet.id != h.packet("add_entity")) continue;
            const auto id = packet.fields.varint().value();
            require(packet.fields.uuid().has_value() && packet.fields.varint() == 28, "tracked cow");
            const auto flags = static_cast<int>((packet.fields.f64().value() - 2.5) / 2.);
            require(flags >= 0 && flags < 4 && !(seen & (1U << flags)), "distinct position for each flag pair");
            seen |= 1U << flags;
            protocol::Writer w;
            w.varint(h.packet("set_entity_data")).varint(id);
            if (flags & 1) w.u8(5).varint(8).boolean(true);
            w.u8(9).varint(3).f32(10.f);
            if (flags) w.u8(15).varint(0).u8(static_cast<std::uint8_t>(flags));
            require(std::ranges::count(frames, w.u8(255).take()) == 1, "one exact initial flag record");
        }
        require(seen == 15, "all four combinations are tracked");
    }
}

// creatures/saved_attributes: a creature with a list of its own shows the
// whole of every attribute that clients are told about, then only what changed.
CIRCUIT_TEST("attributes of its own reach the viewers of a creature") {
    using contracts::AttributeKey;
    using contracts::AttributeOperation;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::zombie, EntityKind::wolf}) {
        Host start(game, portal_rules);
        start.tick({ticket(7, {}, 1), SetDifficulty{2}});
        auto state = start.engine->dump();
        auto& e = state.level(level).entities.emplace_back(kind);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {18, e.id.value};
        e.position = {4.5, 0, 3.5};
        e.seeded = true;
        if (kind == EntityKind::cow) e.animal().no_gravity = e.animal().timers.no_ai = true;
        else if (kind == EntityKind::zombie) e.undead().no_ai = true;
        else e.mob().no_ai = true;
        require(gameplay::import_attributes(e, {
            {AttributeKey::gravity, .04, {}}, {AttributeKey::follow_range, 20., {}},
            {AttributeKey::max_health, 6., {{"ev:m", 4., AttributeOperation::add_value}}},
            {AttributeKey::movement_speed, .3, {{"ev:fast", .5, AttributeOperation::add_multiplied_total},
                                                {"ev:slow", -.25, AttributeOperation::add_multiplied_base}}}},
            start.bundle.protocol), "a list");
        require(e.set_splash_effects({{0, {{0, 5}}}}), "speed for a while");
        Host h(game, portal_rules, &state, 1, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const auto spawn_id = h.packet("add_entity"), attributes = h.packet("update_attributes");
        const auto login = h.selected({spawn_id, attributes});
        const auto spawn = std::ranges::find_if(login, [&](const auto& frame) {
            return protocol::open_packet(frame)->id == spawn_id;
        });
        require(spawn != login.end(), "one tracked creature");
        const auto number = protocol::open_packet(*spawn)->fields.varint().value();
        const int later = h.bundle.protocol == 772;
        const auto speed = [&](protocol::Writer& w, bool fast) {
            w.varint(21 + later).f64(.3).varint(2 + fast)
                .string("ev:fast").f64(.5).u8(2).string("ev:slow").f64(-.25).u8(1);
            if (fast) w.string("minecraft:effect.speed").f64(static_cast<double>(.2f)).u8(2);
        };
        protocol::Writer all, one;
        all.varint(attributes).varint(number).varint(3).varint(13 + later).f64(.04).varint(0)
            .varint(18 + later).f64(6.).varint(1).string("ev:m").f64(4.).u8(0);
        speed(all, true);
        one.varint(attributes).varint(number).varint(1);
        speed(one, false);
        const auto observed = [&](const auto& frames) {
            std::vector<Bytes> filtered;
            for (const auto& frame : frames) {
                auto packet = protocol::open_packet(frame).value();
                if (packet.id == attributes && packet.fields.varint().value() == number) filtered.push_back(frame);
            }
            return filtered;
        };
        auto seen = observed(login);
        require(seen == std::vector<Bytes>{all.take()}, "everything once, and no default speed");
        std::vector<Bytes> changes;
        for (int i = 0; i < 20; ++i) {
            h.tick();
            for (auto& frame : observed(h.selected({attributes}))) changes.push_back(std::move(frame));
        }
        require(changes == std::vector<Bytes>{one.take()}, "the end of the effect sends one attribute");
    }
}

} // namespace
} // namespace circuit::test::avatar

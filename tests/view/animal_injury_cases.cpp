// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
WorldDump falling_young(const char* version, EntityKind kind) {
    Host start(version, portal_rules);
    start.tick({ticket(7, {}, 1), SetGameRule{"doMobLoot", 0}});
    auto state = start.engine->dump();
    auto& e = state.level(level).entities.emplace_back(kind);
    e.assign_spawn_id({1});
    e.uuid = {35, 7};
    e.position = {4.5, -127.9375, 5.5};
    e.animal().activity.origin = animal::BreedOrigin::born;
    e.animal().timers.age = -24000;
    state.next_entity_id = 2;
    return state;
}

CIRCUIT_TEST("falling calves send the void source, health changes, death and final removal exactly once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::pig}) {
        const auto state = falling_young(version, kind);
        Host h(version, portal_rules, &state);
        h.join();
        h.tick();
        h.tick();
        const auto adds = h.selected({h.packet("add_entity")});
        require(adds.size() == 1, "a single visible youngster");
        const auto number = protocol::open_packet(adds.front())->fields.varint().value();
        const std::vector channels{h.packet("damage_event"), h.packet("set_entity_data"), h.packet("entity_event"),
                                   h.packet("remove_entities"), h.packet("set_entity_motion")};
        for (int n = 3; n <= 43; ++n) {
            h.tick();
            auto actual = h.selected(channels);
            std::erase_if(actual, [&](const auto& bytes) {
                auto packet = protocol::open_packet(bytes).value();
                return packet.id != h.packet("remove_entities") && packet.id != h.packet("entity_event") &&
                       packet.fields.varint().value() != number;
            });
            std::vector<Bytes> expected;
            if (n == 3 || n == 13 || n == 23) {
                const int remaining = n == 3 ? 6 : n == 13 ? 2 : 0;
                expected.push_back(h.wire.damage_event(number, 32));
                if (!remaining) expected.push_back(h.wire.entity_event(number, 3));
                const auto body = h.engine->entity(level, {1}).value();
                const auto motion = h.wire.entity_motion(number, body.velocity);
                expected.push_back(motion);
                protocol::Writer data;
                data.varint(h.packet("set_entity_data")).varint(number);
                if (!remaining) data.u8(6).varint(21).varint(7);
                expected.push_back(data.u8(9).varint(3).f32(remaining).u8(255).take());
                expected.push_back(motion);
            } else if (n < 42 && n % 3 == 2) {
                // Between hits the young animal still accelerates, even while dying. It is told every third tick (seen/walkers).
                const auto body = h.engine->entity(level, {1}).value();
                expected.push_back(h.wire.entity_motion(number, body.velocity));
            }
            if (n == 42) {
                expected.push_back(h.wire.entity_event(number, 60));
                expected.push_back(h.wire.remove_entities({number}));
            }
            require(expected == actual, "the hurt delay and dying delay produce no additional injury packets");
        }
    }
}

CIRCUIT_TEST("a new watcher sees the dying pose and zero health without another hit") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cow, EntityKind::pig}) {
        auto state = falling_young(version, kind);
        auto& child = state.level(level).entities.front();
        child.animal().injury = {10, 0, 10};
        Host h(version, portal_rules, &state);
        h.join();
        h.tick();
        h.tick();
        const auto frames = h.selected({h.packet("add_entity"), h.packet("damage_event"), h.packet("set_entity_data")});
        require(!frames.empty(), "spawn frames");
        auto added = std::ranges::find_if(frames, [&](const auto& f) {
            return protocol::open_packet(f)->id == h.packet("add_entity");
        });
        require(added != frames.end() && added + 1 != frames.end(), "a visible dying youngster");
        const auto number = protocol::open_packet(*added)->fields.varint().value();
        const auto metadata = protocol::Writer().varint(h.packet("set_entity_data")).varint(number)
            .u8(6).varint(21).varint(7).u8(9).varint(3).f32(0).u8(16).varint(8).boolean(true).u8(255).take();
        require(added[1] == metadata && std::ranges::none_of(frames, [&](const auto& f) {
            return protocol::open_packet(f)->id == h.packet("damage_event");
        }), "initial state carries the pose and health but no damage replay");
    }
}
} // namespace
} // namespace circuit::test::avatar

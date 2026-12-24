// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/entities.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <bit>
#include <limits>

namespace circuit::test::avatar {
namespace {
using view::EntityView;

CIRCUIT_TEST("creeper cloud tracks the potion color, waiting flag and radius in both protocols") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.tick({ticket(7, {}, 0)});
        constexpr int number = 34;
        EntityView scene(h.bundle, number, std::numeric_limits<std::size_t>::max());
        auto peer = h.network.connect(h.bundle.protocol);
        net::JoinRequest request;
        request.peer = peer;
        h.network.admit(std::move(request));
        require(scene.join(peer, {level, spawn, 0, 256}), "cloud observer");
        scene.publish(*h.engine, h.out);
        const auto meta = h.packet("set_entity_data");
        const auto frames = [&] {
            h.out.flush();
            return h.selected(peer->id(), h.read, {h.packet("bundle_delimiter"), h.packet("add_entity"),
                h.packet("move_entity_pos"), meta, h.packet("set_entity_motion")});
        };
        frames();

        Entity body(EntityKind::area_effect_cloud);
        body.assign_spawn_id({2});
        body.uuid = {7, 21};
        body.position = spawn;
        auto& cloud = body.area_cloud();
        cloud.effects = {{0, {{1, 600}}}, {18, {{0, 150}}}};
        require(cloud.valid(), "speed II and poison I");
        const auto delimiter = protocol::Writer{}.varint(h.packet("bundle_delimiter")).take();
        const auto born = h.wire.spawn_entity(number, {7, 21}, 3, spawn, 0, 0, 0, 0, {});
        const auto appearance = protocol::Writer{}.varint(meta).varint(number).u8(8).varint(3).f32(2.5f)
            .u8(10).varint(17).varint(20).i32(-11545653).u8(255).take();
        std::vector<Bytes> first{delimiter, born, appearance};
        if (h.bundle.protocol == 769) first.push_back(h.wire.entity_motion(number, {}));
        first.push_back(delimiter);
        std::vector<EntityView::BirthUpdate> updates;
        scene.announce(level, body, h.out, true, &updates);
        require(frames() == first, "bundle with combined particle and versioned velocity");
        scene.finish_births(updates, h.out);
        const auto motion = protocol::Writer{}.varint(h.packet("move_entity_pos")).varint(number)
            .i16(0).i16(0).i16(0).boolean(false).take();
        require(frames() == std::vector<Bytes>{motion, appearance}, "one repeat after the blast");

        cloud.age = 1;
        scene.announce(level, body, h.out, false);
        const auto waiting = protocol::Writer{}.varint(meta).varint(number).u8(9).varint(8).boolean(true).u8(255).take();
        require(frames() == std::vector<Bytes>{waiting}, "waiting starts on the first turn");
        cloud.age = 9;
        scene.announce(level, body, h.out, false);
        require(frames().empty(), "no redundant state");
        cloud.age = 10;
        cloud.radius += cloud.decay;
        scene.announce(level, body, h.out, false);
        const auto active = protocol::Writer{}.varint(meta).varint(number).u8(8).varint(3)
            .f32(std::bit_cast<float>(0x401f7777u)).u8(9).varint(8).boolean(false).u8(255).take();
        require(frames() == std::vector<Bytes>{active}, "the first shrink clears waiting");
        ++cloud.age;
        cloud.radius += cloud.decay;
        scene.announce(level, body, h.out, false);
        const auto next = protocol::Writer{}.varint(meta).varint(number).u8(8).varint(3)
            .f32(std::bit_cast<float>(0x401eeeeeu)).u8(255).take();
        require(frames() == std::vector<Bytes>{next}, "subsequent updates contain only the radius");
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/avatar.hpp"
#include "../../src/view/entities.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <span>

namespace circuit::test::avatar {
namespace {
using view::EntityView;

struct Mites : Host {
    EntityView view;
    std::map<net::ConnId, std::size_t> offsets;
    explicit Mites(const char* version, std::string_view rules = portal_rules,
                   view::ChunkProjection projection = view::ChunkProjection::current)
        : Host(version, rules, nullptr, 0, false, {}, false, 2, false, engine_under_test()),
          view(bundle, bundle.protocol == 769 ? 36 : 37, std::numeric_limits<std::size_t>::max(), nullptr, projection) {}
    net::ConnId watch(Vec3 at, std::uint8_t distance = 0, std::uint32_t cap = 256) {
        const auto peer = network.connect(bundle.protocol);
        net::JoinRequest request;
        request.peer = peer;
        network.admit(std::move(request));
        require(view.join(peer, {level, at, distance, cap}), "endermite camera");
        return peer->id();
    }
    Bytes speed(int number) const {
        return protocol::Writer{}.varint(0x7c).varint(number).varint(1).varint(bundle.protocol == 769 ? 21 : 22)
            .f64(.25).varint(0).take();
    }
    std::vector<Bytes> frames(net::ConnId peer) {
        out.flush();
        return selected(peer, offsets[peer],
                        {packet("bundle_delimiter"), packet("add_entity"), packet("set_entity_data"),
                         packet("set_entity_motion"), packet("move_entity_pos"), packet("move_entity_pos_rot"),
                         packet("move_entity_rot"), packet("entity_position_sync"), packet("rotate_head"),
                         packet("update_attributes"), packet("remove_entities")});
    }
};

CIRCUIT_TEST("combat timing follows both captured player clocks and extends without a second entry") {
    for (bool legacy : {true, false}) {
        view::AvatarView::Combat combat;
        int age{};
        const auto until = [&](int turn, int expected) {
            while (age < turn) {
                const auto elapsed = combat.advance();
                ++age;
                if (expected && age == turn) require(elapsed == expected, "elapsed time from the first hit");
                else require(!elapsed, "no early combat end");
            }
        };
        require(!combat.hurt(false), "an environmental wound cannot start combat");
        until(legacy ? 32 : 30, 0);
        require(combat.hurt(true), "living attacker");
        until(341, legacy ? 309 : 311);
        until(legacy ? 393 : 387, 0);
        require(combat.hurt(true), "fresh session");
        until(legacy ? 460 : 436, 0);
        require(!combat.hurt(true), "second hit only renews the timeout");
        until(legacy ? 761 : 741, legacy ? 368 : 354);
        require(combat.hurt(true) && combat.finish() == 0 && !combat.finish(), "fatal first contact");
        require(combat.hurt(true), "another attacker");
        until(age + 256, 0);
        require(!combat.hurt(false), "ordinary damage can extend an existing fight");
        until(age + 290, 0);
        require(combat.finish() == 546, "a later death reports the entire interval");
    }
}

CIRCUIT_TEST("combat notifications retain the observed empty entry and variable duration") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Mites h(version);
        const bool legacy = h.bundle.protocol == 769;
        const auto enter = legacy ? std::byte{0x3d} : std::byte{0x3c};
        const auto end = legacy ? std::byte{0x3c} : std::byte{0x3b};
        require(h.wire.combat_enter() == Bytes{enter} && h.wire.combat_end(0) == Bytes{end, std::byte{}},
                "fatal first contact");
        const auto low = legacy ? std::byte{0xed} : std::byte{0xf2};
        require(h.wire.combat_end(legacy ? 365 : 370) == Bytes{end, low, std::byte{2}},
                "observed elapsed ticks after successive wounds");
    }
}

CIRCUIT_TEST("endermite hurt and death keep the captured hostile channel, position and random fields") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Mites h(version);
        const auto check = [&](bool death, std::uint32_t pitch, std::uint64_t seed, std::array<std::uint8_t, 32> frame) {
            const auto message = h.wire.endermite_hurt_sound(death, 4, -480, 16, std::bit_cast<float>(pitch),
                                                             std::bit_cast<std::int64_t>(seed));
            require(std::ranges::equal(message, std::as_bytes(std::span{frame})), "full sound frame");
        };
        if (h.bundle.protocol == 769) {
            check(false, 0x3f882696U, 0xf143edbcdef524c7ULL,
                  {0x6f, 0xfb, 0x03, 0x05, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x10,
                   0x3f, 0x80, 0x00, 0x00, 0x3f, 0x88, 0x26, 0x96, 0xf1, 0x43, 0xed, 0xbc, 0xde, 0xf5, 0x24, 0xc7});
            check(true, 0x3f905447U, 0xd8f42cb65f9fb05bULL,
                  {0x6f, 0xfa, 0x03, 0x05, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x10,
                   0x3f, 0x80, 0x00, 0x00, 0x3f, 0x90, 0x54, 0x47, 0xd8, 0xf4, 0x2c, 0xb6, 0x5f, 0x9f, 0xb0, 0x5b});
        } else {
            check(false, 0x3f91c24cU, 0x0bd9e757825cc6c7ULL,
                  {0x6e, 0x87, 0x04, 0x05, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x10,
                   0x3f, 0x80, 0x00, 0x00, 0x3f, 0x91, 0xc2, 0x4c, 0x0b, 0xd9, 0xe7, 0x57, 0x82, 0x5c, 0xc6, 0xc7});
            check(true, 0x3f79f681U, 0x7a1e6900a2acd366ULL,
                  {0x6e, 0x86, 0x04, 0x05, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0xfe, 0x20, 0x00, 0x00, 0x00, 0x10,
                   0x3f, 0x80, 0x00, 0x00, 0x3f, 0x79, 0xf6, 0x81, 0x7a, 0x1e, 0x69, 0x00, 0xa2, 0xac, 0xd3, 0x66});
        }
    }
}

CIRCUIT_TEST("endermite birth matches both captured bundles and defers the second health to the tracking pass") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Mites h(version);
        const bool legacy = h.bundle.protocol == 769;
        h.tick({ticket(7, {-1, 0}, 0)});
        Entity mob(EntityKind::endermite);
        mob.assign_spawn_id({15});
        mob.uuid = legacy ? entity::Uuid{0xdbaefc267b8f4199ULL, 0xaff5e1a56460ab42ULL} :
                            entity::Uuid{0xaec869441fbc4153ULL, 0xb3fe35d89c4b6330ULL};
        mob.position = legacy ? Vec3{-1.5, -59.5, 4.75} : Vec3{-4.5, -59.5, 1.75};
        auto& mite = mob.endermite();
        mite.yaw = -127;
        mite.pitch = 29;
        mite.head_yaw = legacy ? 3 : 5;
        const auto a = h.watch(mob.position), b = h.watch({-2, 160, 1});
        h.view.publish(*h.engine, h.out);
        const int number = legacy ? 36 : 37;
        const EntityView::Target key{level, mob.id};
        std::vector<EntityView::BirthUpdate> echoes;
        h.view.announce(level, mob, h.out, true, &echoes);
        const auto delimiter = protocol::Writer{}.varint(h.packet("bundle_delimiter")).take();
        const auto wire = [](const auto& array) {
            const auto bytes = std::as_bytes(std::span{array});
            return Bytes(bytes.begin(), bytes.end());
        };
        const auto spawn = wire(legacy ?
            std::array<std::uint8_t, 53>{0x01, 0x24, 0xdb, 0xae, 0xfc, 0x26, 0x7b, 0x8f, 0x41, 0x99, 0xaf, 0xf5, 0xe1, 0xa5,
                0x64, 0x60, 0xab, 0x42, 0x28, 0xbf, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0,
                0x4d, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x14, 0xa5, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00} :
            std::array<std::uint8_t, 53>{0x01, 0x25, 0xae, 0xc8, 0x69, 0x44, 0x1f, 0xbc, 0x41, 0x53, 0xb3, 0xfe, 0x35, 0xd8,
                0x9c, 0x4b, 0x63, 0x30, 0x28, 0xc0, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0,
                0x4d, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3f, 0xfc, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x14, 0xa5, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
        const auto health = wire(legacy ?
            std::array<std::uint8_t, 9>{0x5d, 0x24, 0x09, 0x03, 0x41, 0x00, 0x00, 0x00, 0xff} :
            std::array<std::uint8_t, 9>{0x5c, 0x25, 0x09, 0x03, 0x41, 0x00, 0x00, 0x00, 0xff});
        const auto move = wire(legacy ?
            std::array<std::uint8_t, 9>{0x2f, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00} :
            std::array<std::uint8_t, 9>{0x2e, 0x25, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
        const std::vector<Bytes> bundle{delimiter, spawn, health, delimiter};
        for (const auto who : {a, b})
            require(h.frames(who) == bundle && h.view.resolve(who, number) == key,
                    "position, both rotations, initial health and zero launch speed");
        require(echoes.size() == 2, "one pending echo per witness");
        h.view.finish_births(echoes, h.out);
        for (const auto who : {a, b}) require(h.frames(who) == std::vector<Bytes>{move, health},
                                             "the repeated metadata follows initial movement");
        h.view.announce(level, mob, h.out, false);
        require(!h.out.pending(), "unchanged state is silent");
        h.engine->advance({});
        h.view.publish(*h.engine, h.out);
        for (const auto who : {a, b}) require(h.frames(who) == std::vector<Bytes>{h.speed(number)},
                                             "the speed follows the birth update exactly once");
        mite.head_yaw = 90;
        mite.health = 5;
        h.view.announce(level, mob, h.out, false);
        server::Wire::PlayerData next{};
        next.health = 5;
        for (const auto who : {a, b})
            require(h.frames(who) == std::vector<Bytes>{h.wire.player_data(number, next), h.wire.head_rotation(number, 90)},
                    "the head rotates independently of the body");
        require(!h.view.retire(key, h.out, {}), "no deferred pickup");
        for (const auto who : {a, b})
            require(h.frames(who) == std::vector<Bytes>{h.wire.remove_entities({number})} && !h.view.resolve(who, number),
                    "normal retirement");
    }
}

CIRCUIT_TEST("endermite tracking uses an inclusive horizontal radius and sends one bundle to a returning observer") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Mites h(version);
        h.tick({AddTicket{1, {8, 0}, 0, TicketType::unknown, 33}});
        Entity mob(EntityKind::endermite);
        mob.assign_spawn_id({17});
        mob.uuid = {3, 4};
        mob.position = {128.5, -60, 8.5};
        const auto near = h.watch({.5, 160, 8.5}, 11);
        const auto far = h.watch({.4, -60, 8.5}, 11);
        const auto capped = h.watch({.5, -60, 8.5}, 11, 127);
        h.view.publish(*h.engine, h.out);
        for (const auto who : {near, far, capped}) {
            require(h.view.columns().watching(who, {level, {8, 0}}), "a sent column independent of entity range");
            h.frames(who);
        }
        const EntityView::Target key{level, mob.id};
        h.view.announce(level, mob, h.out, false);
        const int number = h.view.network_id(near, key).value();
        const auto first = h.frames(near);
        require(first.size() == 5 && first[3] == h.speed(number) &&
                first[1] == h.wire.spawn_entity(number, {3, 4}, 40, mob.position, 0, 0, 0, 0, {}) &&
                h.frames(far).empty() && h.frames(capped).empty(), "128 is inside, 128.1 and smaller caps are outside");
        h.view.move(far, {level, {.5, -60, 8.5}, 11, 256});
        h.view.announce(level, mob, h.out, false);
        require(h.frames(far) == first && h.frames(near).empty() && h.frames(capped).empty(),
                "a returning viewer gets neither a birth echo nor a replay for existing viewers");
    }
}

CIRCUIT_TEST("older entity projections never announce a pearl monster") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool current : {false, true}) {
        Mites h(version, current ? player_rules : portal_rules,
                current ? view::ChunkProjection::current : view::ChunkProjection::first_generation);
        h.tick({ticket(7, {}, 0)});
        const auto who = h.watch(spawn);
        h.view.publish(*h.engine, h.out);
        h.frames(who);
        Entity mob(EntityKind::endermite);
        mob.assign_spawn_id({17});
        mob.uuid = {3, 4};
        mob.position = spawn;
        h.view.announce(level, mob, h.out);
        require(h.view.visible(who).empty() && h.frames(who).empty(), "historical contract");
    }
}
} // namespace
} // namespace circuit::test::avatar

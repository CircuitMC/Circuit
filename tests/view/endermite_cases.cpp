// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/gameplay/item_ids.hpp>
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
                         packet("update_attributes"), packet("set_equipment"), packet("remove_entities")});
    }
};

CIRCUIT_TEST("drowned conversion projects a single inherited fire frame and defers only the adult speed") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Mites h(game);
        const bool old = h.bundle.protocol == 769;
        h.tick({ticket(7, {}, 0)});
        const Vec3 at{3.5, 64, 7.5};
        const auto viewer = h.watch(at);
        h.view.publish(*h.engine, h.out);
        const auto delimiter = protocol::Writer{}.varint(h.packet("bundle_delimiter")).take();
        for (unsigned row = 0; row < 6; ++row) {
            const bool baby = row & 1;
            const bool converted = row < 4;
            const bool burning = converted && (row & 2);
            const bool initial_speed = !converted || baby;
            Entity body(EntityKind::drowned);
            body.assign_spawn_id({15 + row});
            body.uuid = {1, 4 + row};
            body.position = at;
            auto& z = body.drowned();
            z.baby = baby;
            z.yaw = z.head_yaw = -55;
            z.pitch = 31;
            const int number = (old ? 36 : 37) + static_cast<int>(row);
            const auto spawn = h.wire.spawn_entity(number, {1, 4 + row}, 36, at, 31, -55, -55, 0, {});
            protocol::Writer metadata;
            metadata.varint(h.packet("set_entity_data")).varint(number);
            if (burning) metadata.u8(0).varint(0).u8(1);
            metadata.u8(9).varint(3).f32(20);
            if (baby) metadata.u8(16).varint(8).boolean(true);
            const auto data = metadata.u8(255).take();
            protocol::Writer movement;
            movement.varint(h.packet("update_attributes")).varint(number).varint(1)
                .varint(old ? 21 : 22).f64(.23f).varint(baby);
            if (baby) movement.string("minecraft:baby").f64(.5).u8(1);
            const auto speed = movement.take();
            const auto move = protocol::Writer{}.varint(h.packet("move_entity_pos")).varint(number)
                .i16(0).i16(0).i16(0).boolean(false).take();
            std::vector<EntityView::BirthUpdate> pending;
            std::optional<EntityView::Conversion> link;
            if (converted) link = EntityView::Conversion{burning};
            h.view.announce(level, body, h.out, true, &pending, nullptr, {}, {}, link);
            std::vector<Bytes> birth{delimiter, spawn, data}, repeat{move, data}, first;
            if (initial_speed) {
                birth.push_back(speed);
                repeat.push_back(speed);
            }
            birth.push_back(delimiter);
            require(h.frames(viewer) == birth, "matching adult or baby spawn bundle");
            h.view.finish_births(pending, h.out);
            require(h.frames(viewer) == repeat, "one zero movement and repeated metadata");
            h.view.announce(level, body, h.out, false);
            require(h.frames(viewer).empty(), "publishing again before a turn cannot clear the inherited flag");
            if (burning) first.push_back(protocol::Writer{}.varint(h.packet("set_entity_data")).varint(number)
                                         .u8(0).varint(0).u8(0).u8(255).take());
            if (!initial_speed) first.push_back(speed);
            ++body.tick_count;
            h.view.announce(level, body, h.out, false);
            require(h.frames(viewer) == first, "clear transient fire and publish the deferred attribute once");
            h.view.announce(level, body, h.out, false);
            require(h.frames(viewer).empty(), "stable presentation");
            bool rejected{};
            try { h.view.announce(level, body, h.out, true, nullptr, nullptr, {}, {}, EntityView::Conversion{}); }
            catch (const std::logic_error&) { rejected = true; }
            require(rejected && h.frames(viewer).empty(), "a stale conversion cannot restart birth feedback");
        }
    }
}

CIRCUIT_TEST("zombie birth carries age, two independent clocks and the observed speed modifier on both releases") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool baby : {false, true}) {
        Mites h(game);
        const bool old = h.bundle.protocol == 769;
        h.tick({ticket(7, {}, 0)});
        Entity body(EntityKind::zombie);
        body.assign_spawn_id({15});
        body.uuid = {1, 4};
        body.position = {3.5, 64, 7.5};
        auto& z = body.zombie();
        z.no_gravity = z.no_ai = z.left_handed = true;
        z.baby = baby;
        z.yaw = 45;
        z.pitch = -15;
        z.head_yaw = 180;
        z.conversion_time = 13;
        const auto viewer = h.watch(body.position);
        h.view.publish(*h.engine, h.out);
        const int number = old ? 36 : 37;
        const auto delimiter = protocol::Writer{}.varint(h.packet("bundle_delimiter")).take();
        const auto spawn = h.wire.spawn_entity(number, {1, 4}, old ? 143 : 145, body.position, -15, 45, 180, 0, {});
        protocol::Writer metadata;
        metadata.varint(h.packet("set_entity_data")).varint(number).u8(5).varint(8).boolean(true)
            .u8(9).varint(3).f32(20).u8(15).varint(0).u8(3);
        if (baby) metadata.u8(16).varint(8).boolean(true);
        const auto data = metadata.u8(18).varint(8).boolean(true).u8(255).take();
        protocol::Writer movement;
        movement.varint(0x7c).varint(number).varint(1).varint(old ? 21 : 22).f64(.23f).varint(baby);
        if (baby) movement.string("minecraft:baby").f64(.5).u8(1);
        const auto speed = movement.take();
        const auto move = protocol::Writer{}.varint(h.packet("move_entity_pos")).varint(number)
            .i16(0).i16(0).i16(0).boolean(false).take();
        std::vector<EntityView::BirthUpdate> pending;
        h.view.announce(level, body, h.out, true, &pending);
        require(h.frames(viewer) == std::vector<Bytes>{delimiter, spawn, data, speed, delimiter},
                "zombie type, age and actual base speed inside the initial bundle");
        h.view.finish_births(pending, h.out);
        require(h.frames(viewer) == std::vector<Bytes>{move, data, speed}, "one repeated pair after movement");
        h.view.announce(level, body, h.out, false);
        require(h.frames(viewer).empty(), "stable publication");
        z.conversion_time = -1;
        z.aggressive = true;
        z.head_yaw = 90;
        h.view.announce(level, body, h.out, false);
        const auto delta = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(number)
            .u8(15).varint(0).u8(7).u8(18).varint(8).boolean(false).u8(255).take();
        require(h.frames(viewer) == std::vector<Bytes>{delta, h.wire.head_rotation(number, 90)},
                "changed conversion and raised arms preserve the other bits");
        server::Wire::PlayerData invalid{};
        invalid.converting = false;
        invalid.main_hand = 1;
        bool rejected{};
        try { (void)h.wire.player_data(1, invalid); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "index 18 cannot describe both a player and a zombie");
    }
}

CIRCUIT_TEST("zombie equipment sends all six slots at birth and applies armor once the first turn runs") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Mites h(game);
        const bool old = h.bundle.protocol == 769;
        h.tick({ticket(7, {}, 0)});
        Entity body(EntityKind::zombie);
        body.assign_spawn_id({16});
        body.position = {4.5, 64, 7.5};
        const auto viewer = h.watch(body.position);
        h.view.publish(*h.engine, h.out);
        const int number = old ? 36 : 37;
        using namespace gameplay::items;
        gameplay::ZombieProfile profile;
        profile.equipment = {{{iron_sword, 1}, {shield, 1}, {iron_boots, 1}, {iron_leggings, 1},
                              {iron_chestplate, 1}, {iron_helmet, 1}}};
        require(body.zombie().loadout.set(profile), "six equipped items");
        const auto ids = old ? std::array{864, 1214, 898, 897, 896, 895} : std::array{890, 1243, 924, 923, 922, 921};
        std::vector<std::pair<std::uint8_t, server::WireStack>> slots;
        for (std::uint8_t i = 0; i < ids.size(); ++i) slots.emplace_back(i, server::WireStack{ids[i], 1, 0, {}});
        const auto packet = h.wire.set_equipment(number, slots);
        h.view.announce(level, body, h.out);
        auto frames = h.frames(viewer);
        require(frames.size() == 9 && frames.at(4) == packet && frames.at(3) == frames.back(),
                "the first visible equipment follows speed");
        body.tick_count = 1;
        h.view.announce(level, body, h.out, false);
        frames = h.frames(viewer);
        protocol::Writer expected;
        expected.varint(0x7c).varint(number).varint(2);
        constexpr std::array names{"boots", "leggings", "chestplate", "helmet"};
        constexpr std::array values{2., 5., 6., 2.};
        for (int key : {0, 1}) {
            expected.varint(key).f64(key ? 0. : 2.).varint(4);
            for (unsigned i = 0; i < names.size(); ++i)
                expected.string(std::string("minecraft:armor.") + names[i]).f64(key ? 0. : values[i]).u8(0);
        }
        require(frames == std::vector<Bytes>{packet, expected.take()}, "first turn applies armor and toughness");
        h.view.announce(level, body, h.out, false);
        require(h.frames(viewer).empty(), "no repeat when hands and armor are unchanged");
        profile.equipment[5].damage = 1;
        require(body.zombie().loadout.set(profile), "sun damage to the helmet");
        h.view.announce(level, body, h.out, false);
        slots = {{5, {ids[5], 1, 1, {}}}};
        require(h.frames(viewer) == std::vector<Bytes>{h.wire.set_equipment(number, slots)},
                "wear alone leaves the armor modifiers unchanged");
        profile.equipment[5] = {};
        require(body.zombie().loadout.set(profile), "broken helmet");
        h.view.announce(level, body, h.out, false);
        frames = h.frames(viewer);
        slots = {{5, {}}};
        require(frames.size() == 2 && frames[0] == h.wire.set_equipment(number, slots),
                "a broken slot clears before the armor reset");
    }
}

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
        mob.tick_count = 1;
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

CIRCUIT_TEST("endermite traits publish gravity, handedness and AI in the first metadata and on a birth echo") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Mites h(version);
        h.tick({ticket(30, {}, 0)});
        const auto viewer = h.watch(spawn);
        h.view.publish(*h.engine, h.out);
        h.frames(viewer);
        for (unsigned mask = 0; mask < 8; ++mask) {
            Entity e(EntityKind::endermite);
            e.assign_spawn_id({9 + mask});
            e.uuid = {13, e.id.value};
            e.position = spawn;
            auto& traits = e.endermite().traits;
            traits.no_ai = mask & 1;
            traits.left_handed = mask & 2;
            traits.no_gravity = mask & 4;
            require(e.set_animal_name({}, true), "visible without a custom name");
            h.view.announce(level, e, h.out);
            const int number = h.view.network_id(viewer, {level, e.id}).value();
            auto data = protocol::Writer{};
            data.varint(h.packet("set_entity_data")).varint(number).u8(3).varint(8).boolean(true);
            if (mask & 4) data.u8(5).varint(8).boolean(true);
            data.u8(9).varint(3).f32(8.f);
            if (mask & 3) data.u8(15).varint(0).u8(static_cast<std::uint8_t>(mask & 3));
            const auto metadata = data.u8(255).take();
            const auto frames = h.frames(viewer);
            require(frames.size() == 6 && frames.at(2) == metadata && frames.at(5) == metadata,
                    "birth and echo carry the same ordered nondefault entries");
            h.view.announce(level, e, h.out, false);
            require(h.frames(viewer).empty(), "the ordinary tracking pass does not repeat a trait");
        }
        server::Wire::PlayerData conflict{};
        conflict.absorption = 1.f;
        conflict.mob_flags = 3;
        bool rejected{};
        try { (void)h.wire.player_data(17, conflict); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "index 15 cannot describe a player and a mob together");
    }
}

CIRCUIT_TEST("endermite traits delay a cold fire flag and the unmodified movement base until the first turn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Mites h(version);
        h.tick({ticket(31, {}, 0)});
        const bool older = h.bundle.protocol == 769;
        auto viewer = h.watch(spawn);
        h.view.publish(*h.engine, h.out);
        h.frames(viewer);
        Entity e(EntityKind::endermite);
        e.assign_spawn_id({9});
        e.uuid = {31, 7};
        e.position = spawn;
        e.seeded = true;
        auto& m = e.endermite();
        m.health = 3;
        m.traits = {true, true, false, false, 8};
        m.activity.arrow_fire = 119;
        h.view.announce(level, e, h.out, false);
        const auto number = h.view.network_id(viewer, {level, e.id}).value();
        const auto initial = protocol::Writer{}.varint(older ? 0x5d : 0x5c).varint(number).u8(5).u8(8).u8(1)
            .u8(9).u8(3).f32(3.f).u8(15).u8(0).u8(1).u8(255).take();
        const auto first = h.frames(viewer);
        require(first.size() == (older ? 5U : 4U) && first.at(2) == initial,
                "the wound is visible before the first effect update");
        if (older) require(first.back() == protocol::Writer{}.varint(0x2f).varint(number).i16(0).i16(0).i16(0)
                           .boolean(false).take(), "legacy initial zero movement without a second metadata frame");
        h.view.announce(level, e, h.out, false);
        require(h.frames(viewer).empty(), "camera updates do not advance cold clocks");
        ++e.tick_count;
        --m.traits.restored_hurt;
        --m.activity.arrow_fire;
        h.view.announce(level, e, h.out, false);
        const auto flame = protocol::Writer{}.varint(older ? 0x5d : 0x5c).varint(number).u8(0).u8(0).u8(1).u8(255).take();
        require(h.frames(viewer) == std::vector<Bytes>{flame, h.speed(number)}, "fire precedes the first speed update");
        h.view.announce(level, e, h.out, false);
        require(h.frames(viewer).empty(), "no duplicate updates for an unchanged creature");
    }
}
CIRCUIT_TEST("creature air delivers frozen data before the refreshed movement speed on both releases") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool mite : {false, true}) {
        Mites h(version);
        h.tick({ticket(31, {}, 0)});
        auto viewer = h.watch(spawn);
        h.view.publish(*h.engine, h.out);
        h.frames(viewer);
        Entity e(mite ? EntityKind::endermite : EntityKind::cow);
        e.assign_spawn_id({11});
        e.uuid = {31, 8};
        e.position = spawn;
        e.seeded = true;
        e.tick_count = 2;
        e.frozen_ticks = 139;
        if (mite) e.endermite().traits = {true, true};
        else e.animal().timers.no_ai = e.animal().no_gravity = true;
        h.view.announce(level, e, h.out, false);
        const auto number = h.view.network_id(viewer, {level, e.id}).value();
        const auto metadata = [&] {
            return protocol::Writer{}.varint(h.packet("set_entity_data")).varint(number)
                .u8(7).varint(1).varint(e.frozen_ticks).u8(255).take();
        };
        const auto speed = [&](double amount) {
            protocol::Writer w;
            w.varint(h.packet("update_attributes")).varint(number).varint(1).varint(h.bundle.protocol == 769 ? 21 : 22)
                .f64(mite ? .25 : .2f).varint(amount != 0);
            if (amount) w.string("minecraft:powder_snow").f64(amount).u8(0);
            return w.take();
        };
        require(h.frames(viewer).at(3) == speed(0), "a raw count has no speed modifier until the support check");
        ++e.tick_count;
        e.frozen_ticks = 140;
        e.contact.frost_modifier = true;
        h.view.announce(level, e, h.out, false);
        require(h.frames(viewer) == std::vector{metadata(), speed(-.05f)}, "frozen value first, then the speed");
        h.view.announce(level, e, h.out, false);
        require(h.frames(viewer).empty(), "camera refresh does not repeat the modifier");
        ++e.tick_count;
        h.view.announce(level, e, h.out, false);
        require(h.frames(viewer) == std::vector<Bytes>{speed(-.05f)}, "a fully frozen creature refreshes the speed each step");
        ++e.tick_count;
        e.frozen_ticks = 138;
        e.contact.frost_modifier = false;
        h.view.announce(level, e, h.out, false);
        require(h.frames(viewer) == std::vector{metadata(), speed(0)}, "the modifier clears without waiting for zero");
    }
}

CIRCUIT_TEST("creature air and frost occupy independent signed metadata slots at first sight and on thaw") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool mite : {false, true}) {
        Mites h(version);
        h.tick({ticket(31, {}, 0)});
        auto viewer = h.watch(spawn);
        h.view.publish(*h.engine, h.out);
        h.frames(viewer);
        Entity e(mite ? EntityKind::endermite : EntityKind::cow);
        e.assign_spawn_id({11});
        e.uuid = {31, 8};
        e.position = spawn;
        e.seeded = true;
        e.tick_count = 2;
        e.air = -19;
        e.frozen_ticks = INT32_MIN;
        if (mite) e.endermite().traits = {true, true};
        else e.animal().timers.no_ai = e.animal().no_gravity = true;
        h.view.announce(level, e, h.out, false);
        const auto number = h.view.network_id(viewer, {level, e.id}).value();
        const auto metadata = [&](bool initial) {
            protocol::Writer bytes;
            bytes.varint(h.packet("set_entity_data")).varint(number);
            if (initial) bytes.u8(1).varint(1).varint(-19).u8(5).u8(8).u8(1);
            bytes.u8(7).varint(1).varint(e.frozen_ticks);
            if (initial) bytes.u8(9).u8(3).f32(mite ? 8.f : 10.f).u8(15).u8(0).u8(1);
            return bytes.u8(255).take();
        };
        require(h.frames(viewer).at(2) == metadata(true), "frozen count follows gravity and precedes health");
        for (auto next : {-1, 0, 139, 140, INT32_MAX, 0}) {
            h.view.announce(level, e, h.out, false);
            require(h.frames(viewer).empty(), "no redundant frozen field");
            e.frozen_ticks = next;
            h.view.announce(level, e, h.out, false);
            require(h.frames(viewer) == std::vector<Bytes>{metadata(false)},
                    "a change to the other counter is unnecessary");
        }
    }
}

CIRCUIT_TEST("creature air sends signed metadata at first sight and only repeats it after a change") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool mite : {false, true}) {
        Mites h(version);
        h.tick({ticket(31, {}, 0)});
        auto viewer = h.watch(spawn);
        h.view.publish(*h.engine, h.out);
        h.frames(viewer);
        Entity e(mite ? EntityKind::endermite : EntityKind::cow);
        e.assign_spawn_id({9});
        e.uuid = {31, 7};
        e.position = spawn;
        e.seeded = true;
        e.tick_count = 2;
        e.air = -32769;
        if (mite) e.endermite().traits = {true, true};
        else e.animal().timers.no_ai = e.animal().no_gravity = true;
        h.view.announce(level, e, h.out, false);
        const auto number = h.view.network_id(viewer, {level, e.id}).value();
        const auto metadata = [&](int air, bool initial) {
            protocol::Writer bytes;
            bytes.varint(h.packet("set_entity_data")).varint(number).u8(1).varint(1).varint(air);
            if (initial) bytes.u8(5).u8(8).u8(1).u8(9).u8(3).f32(mite ? 8.f : 10.f).u8(15).u8(0).u8(1);
            return bytes.u8(255).take();
        };
        require(h.frames(viewer).at(2) == metadata(e.air, true), "tracked air precedes gravity and health");
        for (auto next : {-32770, -19, 0, 299, 300, 301}) {
            h.view.announce(level, e, h.out, false);
            require(h.frames(viewer).empty(), "an idle subscription does not resend air");
            e.air = next;
            h.view.announce(level, e, h.out, false);
            require(h.frames(viewer) == std::vector<Bytes>{metadata(e.air, false)},
                    "an air-only change includes the final return to full supply");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar

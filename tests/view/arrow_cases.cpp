// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/sound_seed.hpp"
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::test::avatar {
namespace {
struct Archery : Host {
    net::ConnId other{};
    std::size_t cursor{};
    int shooter{};

    Archery(const char* version, view::ChunkProjection camera = view::ChunkProjection::current)
        : Host(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test(),
               std::numeric_limits<std::size_t>::max(), camera) {
        join();
        watch();
        tick();
        const auto login = selected({packet("login")});
        require(login.size() == 1, "the shooter receives one login");
        shooter = protocol::open_packet(login.front())->fields.i32().value();
        const auto roster = selected(other, cursor, {packet("add_entity")});
        require(roster.size() == 1 && protocol::open_packet(roster.front())->fields.varint().value() == shooter,
                "the witness knows the shooter's number");
        network.receive(other, play("move_player_pos_rot").f64(-2.5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
        tick({SetPlayerSlot{player, hotbar_first, {items::bow, 1}},
              SetPlayerSlot{player, offhand_slot, {items::arrow, 4}}});
        selected({});
        selected(other, cursor, {});
    }

    void watch() {
        const auto peer = network.connect(bundle.protocol);
        other = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(other, play("accept_teleportation").varint(1).take());
        cursor = 0;
    }

    Entity fire(std::uint16_t ticks, float pitch, std::uint64_t random, std::uint8_t slot = hotbar_first) {
        const EntityId target{engine->dump().next_entity_id};
        tick({PlayerBow{player, slot, ticks, -25.f, pitch, random}});
        const auto entity = engine->appearance(level, target);
        require(entity && entity->kind == EntityKind::arrow && entity->arrow().shot &&
                    entity->arrow().shot->owner == player && entity->arrow().shot->critical == (ticks >= 20),
                "a committed bow release owns its initial direction and draw state");
        return *entity;
    }
    std::vector<int> tracking() const {
        return {packet("bundle_delimiter"), packet("add_entity"), packet("set_entity_motion"),
                packet("move_entity_pos_rot"), packet("move_entity_pos"), packet("move_entity_rot"),
                packet("entity_position_sync"), packet("set_entity_data"), packet("rotate_head"),
                packet("take_item_entity"), packet("remove_entities")};
    }
    std::vector<Bytes> follow(bool witness, int id) {
        auto frames = witness ? selected(other, cursor, tracking()) : selected(tracking());
        std::erase_if(frames, [&](const auto& bytes) {
            auto p = protocol::open_packet(bytes).value();
            if (p.id == packet("bundle_delimiter")) return false;
            if (p.id == packet("remove_entities")) (void)p.fields.varint().value();
            return p.fields.varint().value() != id;
        });
        return frames;
    }
};

Bytes advance(const Archery& h, int number, const Entity& arrow, Vec3 last) {
    const auto delta = [](double n, double base) {
        return static_cast<std::int16_t>(std::floor(4096 * n + .5) - std::floor(4096 * base + .5));
    };
    const auto& shot = *arrow.arrow().shot;
    const auto pos = arrow.position;
    return protocol::Writer().varint(h.packet("move_entity_pos_rot")).varint(number)
        .i16(delta(pos.x, last.x)).i16(delta(pos.y, last.y)).i16(delta(pos.z, last.z))
        .angle(shot.yaw).angle(shot.pitch).boolean(arrow.on_ground).take();
}

Bytes arrow_spawn(const Host& h, int number, const Entity& arrow, int owner) {
    const auto& shot = *arrow.arrow().shot;
    return h.wire.spawn_entity(number, {arrow.uuid.high, arrow.uuid.low}, 6, arrow.position, shot.pitch, shot.yaw,
                               0, owner, arrow.velocity);
}

CIRCUIT_TEST("player arrow launch bundles preserve hand breakage and repeat only their initial metadata") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto slot : {0, 36, 45}) {
            Archery h(version);
            const auto held = static_cast<std::uint8_t>(slot ? slot : hotbar_first);
            const auto ammo = static_cast<std::uint8_t>(slot == 45 ? hotbar_first : offhand_slot);
            ItemStack bow{items::bow, 1};
            if (slot) bow.damage = static_cast<std::uint16_t>(items::max_damage(bow) - 1);
            h.tick({SetPlayerSlot{player, held, bow}, SetPlayerSlot{player, ammo, {items::arrow, 1}}});
            h.selected({});
            h.selected(h.other, h.cursor, {});
            const bool critical = slot != 0;
            const auto origin = h.fire(critical ? 20 : 3, 0, 741, held);
            std::vector channels{h.packet("bundle_delimiter"), h.packet("add_entity"), h.packet("set_entity_motion"),
                                 h.packet("set_entity_data"), h.packet("sound"), h.packet("entity_event"),
                                 h.packet("move_entity_pos_rot")};
            const auto observed = h.selected(channels);
            const auto witness = h.selected(h.other, h.cursor, channels);
            const auto add = std::ranges::find_if(observed, [&](const Bytes& bytes) {
                return protocol::open_packet(bytes)->id == h.packet("add_entity");
            });
            require(add != observed.end(), "one visible projectile");
            const auto number = protocol::open_packet(*add)->fields.varint().value();
            const Bytes delimiter{std::byte{0}};
            const auto mark = protocol::Writer().varint(h.packet("set_entity_data")).varint(number)
                .u8(8).u8(0).u8(1).u8(255).take();
            std::vector<Bytes> expected{delimiter, arrow_spawn(h, number, origin, h.shooter)};
            if (critical) expected.push_back(mark);
            if (h.bundle.protocol == 769) expected.push_back(h.wire.entity_motion(number, origin.velocity));
            expected.push_back(delimiter);
            if (slot) expected.push_back(h.wire.entity_event(h.shooter, slot == 45 ? 48 : 47));
            const auto& records = h.engine->events();
            const auto sound = std::ranges::find(records, TraceKind::arrow_shot_sound, &TraceRecord::kind);
            require(sound != records.end() && sound->a == origin.id.value, "the recorded release names this arrow");
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound->c));
            expected.push_back(h.wire.arrow_sound(false, 4, 0, 4, pitch, server::scatter(1)));
            expected.push_back(advance(h, number, origin, origin.position));
            if (critical) expected.push_back(mark);
            for (auto frames : {observed, witness}) {
                std::erase_if(frames, [&](const Bytes& bytes) {
                    auto p = protocol::open_packet(bytes).value();
                    return (p.id == h.packet("set_entity_data") || p.id == h.packet("set_entity_motion") ||
                            p.id == h.packet("move_entity_pos_rot")) && p.fields.varint() != number;
                });
                require(frames == expected, "both viewers see spawn, optional break, sound and the first movement");
            }
        }
    }
}

CIRCUIT_TEST("player arrow landing and later subscriptions share one update interval during a pause") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Archery h(version);
        std::vector<CommandBody> wall;
        for (int x = 0; x < 6; ++x) wall.push_back(place({x, 1, 4}, blocks::stone()));
        h.tick(std::move(wall));
        h.selected({});
        const auto start = h.fire(20, 0, 713);
        const auto launch = h.selected({h.packet("add_entity")});
        require(launch.size() == 1, "one arrow");
        const auto number = protocol::open_packet(launch.front())->fields.varint().value();
        h.selected(h.other, h.cursor, {});
        int elapsed{};
        while (elapsed < 5 && !h.engine->entity(level, start.id).value().arrow().in_ground) {
            h.tick();
            ++elapsed;
        }
        const auto landed = h.engine->entity(level, start.id).value();
        require(landed.arrow().in_ground && !landed.arrow().shot->critical, "the wall stopped the arrow");
        const auto meta = protocol::Writer().varint(h.packet("set_entity_data")).varint(number)
            .u8(8).u8(0).u8(0).u8(10).u8(8).u8(1).u8(255).take();
        const std::vector<Bytes> expected{h.wire.entity_motion(number, {}), advance(h, number, landed, start.position), meta};
        require(h.follow(false, number) == expected && h.follow(true, number) == expected,
                "movement is from the last sent position and the critical flag clears on impact");

        h.network.leave(h.other);
        h.tick();
        h.watch();
        h.tick();
        elapsed += 2;
        const auto same = h.selected(h.other, h.cursor, {h.packet("add_entity")});
        require(std::ranges::find(same, arrow_spawn(h, number, landed, h.shooter)) != same.end(),
                "one returning viewer gets the same arrow number, UUID, orientation and current owner");
        h.selected({});
        // The launch has told the first tick already: 20 moves are told, as on official servers (seen/shots).
        for (++elapsed; elapsed <= 19; ++elapsed) {
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            std::vector<Bytes> motion;
            if (elapsed == 19) motion.push_back(advance(h, number, landed, landed.position));
            require(h.follow(false, number) == motion && h.follow(true, number) == motion,
                    "both observers follow the same twenty-publication phase even without a simulation tick");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

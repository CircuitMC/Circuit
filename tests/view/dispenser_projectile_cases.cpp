// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/item_argument.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr auto face = Direction::east;

void fire(Host& h, std::vector<CommandBody> setup, std::vector<CommandBody> power) {
    h.tick(std::move(setup));
    h.tick(std::move(power));
    h.tick();
    h.tick();
    h.selected({});
    h.tick();
}

CIRCUIT_TEST("dispenser projectile bundles and paired effects precede the first tracker updates for both viewers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool legacy = bundle.protocol == 769;
        const auto jar = official_jar(legacy ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        std::shared_ptr<server::ServerData> data;
        if (jar) data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test());
        h.join();
        const auto peer = h.network.connect(bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{7, 8}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        const BlockPos left{4, 3, 2}, right{4, 3, 7};
        ItemStack arrow{items::arrow, 3};
        if (data) {
            const auto ctx = server::component_context(bundle, data->registries);
            const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
            const auto item = server::item_argument("tipped_arrow[potion_contents={custom_color:1193046}]",
                                                    tables, h.wire.components(), ctx);
            require(item && item->stack.item == items::tipped_arrow, "colored ammunition");
            arrow = item->stack;
            arrow.count = 3;
        }
        const auto patch = ComponentPatch::make(bundle.protocol, {{0, {std::byte{10}, std::byte{1}, std::byte{0},
            std::byte{1}, std::byte{'x'}, std::byte{1}, std::byte{0}}}}, {}, {});
        h.tick({place(left, blocks::dispenser(face)), InsertItem{left, 0, arrow},
                place(right, blocks::dispenser(face)), InsertItem{right, 0, {items::snowball, 3, 0, patch}}});
        h.tick({place(left.relative(Direction::west), blocks::redstone_block()),
                place(right.relative(Direction::west), blocks::redstone_block())});
        h.tick();
        h.tick();
        h.selected({});
        std::size_t cursor{};
        h.selected(bob, cursor, {});
        h.tick();

        const auto delimiter = h.packet("bundle_delimiter");
        const auto metadata = h.packet("set_entity_data");
        const auto spawn = h.packet("add_entity");
        const auto motion = h.packet("set_entity_motion");
        const auto move = h.packet("move_entity_pos");
        const auto rotate = h.packet("move_entity_pos_rot");
        const std::vector ids{delimiter, metadata, spawn, motion, move, rotate, h.packet("level_event")};
        const auto check = [&](std::vector<Bytes> frames) {
            std::erase_if(frames, [&](const Bytes& frame) {
                auto packet = protocol::open_packet(frame).value();
                if (packet.id != metadata && packet.id != motion && packet.id != move && packet.id != rotate)
                    return false;
                return packet.fields.varint().value() <= 2;
            });
            std::vector<Bytes> expected, delayed;
            const auto fence = protocol::Writer().varint(delimiter).take();
            unsigned count{};
            for (const auto& event : h.engine->events()) {
                if (event.kind != TraceKind::entity_spawned) continue;
                const auto body = h.engine->appearance(level, {event.a}).value();
                const bool bolt = body.kind == EntityKind::arrow;
                require(bolt || body.kind == EntityKind::snowball, "only the two fired projectiles");
                const auto p = bolt ? left : right;
                expected.push_back(fence);
                auto packet = protocol::open_packet(frames.at(expected.size())).value();
                require(packet.id == spawn, "bundle starts with the entity");
                const auto id = packet.fields.varint().value();
                const auto yaw = bolt ? body.arrow().shot->yaw : body.snowball().thrown->yaw;
                const auto pitch = bolt ? body.arrow().shot->pitch : body.snowball().thrown->pitch;
                expected.push_back(h.wire.spawn_entity(id, {body.uuid.high, body.uuid.low}, bolt ? 6 : legacy ? 113 : 115,
                                                       body.position, pitch, yaw, 0, 0, body.velocity));
                Bytes mark;
                if (!bolt) mark = h.wire.item_metadata(id, {h.item(items::snowball), 1, 0, patch});
                else if (data) {
                    server::Wire::ArrowData fields;
                    fields.color = 0x123456;
                    mark = h.wire.arrow_metadata(id, fields);
                }
                if (!mark.empty()) expected.push_back(mark);
                if (legacy) expected.push_back(h.wire.entity_motion(id, body.velocity));
                expected.push_back(fence);
                expected.push_back(h.wire.level_event(1002, {p.x, p.y, p.z}, 0));
                expected.push_back(h.wire.level_event(2000, {p.x, p.y, p.z}, 5));
                protocol::Writer first;
                first.varint(bolt ? rotate : move).varint(id).i16(0).i16(0).i16(0);
                if (bolt) first.angle(yaw).angle(pitch);
                delayed.push_back(first.boolean(false).take());
                if (!mark.empty()) delayed.push_back(mark);
                ++count;
            }
            expected.insert(expected.end(), delayed.begin(), delayed.end());
            require(count == 2 && frames == expected, "owner zero, versioned motion, sound, smoke, then repeated fields");
        };
        check(h.selected(ids));
        check(h.selected(bob, cursor, ids));
    }
}

CIRCUIT_TEST("dispenser projectile blocked outlets still launch while droppers only eject the item") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const BlockPos pos{3, 4, 3};
        const auto power = place(pos.relative(Direction::west), blocks::redstone_block());
        fire(h, {place(pos, blocks::dispenser(face)), place(pos.relative(face), blocks::stone()),
                 insert(pos, 0, items::snowball, 2)}, {power});
        const std::vector ids{h.packet("add_entity"), h.packet("level_event"), h.packet("entity_event"),
                              h.packet("remove_entities")};
        const auto frames = h.selected(ids);
        require(frames.size() == 5 && protocol::open_packet(frames[0])->id == ids[0], "one visible blocked launch");
        const auto id = protocol::open_packet(frames[0])->fields.varint().value();
        require(frames[1] == h.wire.level_event(1002, {3, 4, 3}, 0) &&
                frames[2] == h.wire.level_event(2000, {3, 4, 3}, 5) && frames[3] == h.wire.entity_event(id, 3) &&
                frames[4] == h.wire.remove_entities({id}), "outlet feedback before contact and retirement");

        const BlockPos dropper{3, 4, 8};
        fire(h, {place(dropper, blocks::dispenser(face, true)), insert(dropper, 0, items::arrow, 3)},
             {place(dropper.relative(Direction::west), blocks::redstone_block())});
        const auto ejection = h.selected(ids);
        require(ejection.size() == 3 && protocol::open_packet(ejection[0])->id == ids[0] &&
                ejection[1] == h.wire.level_event(1000, {3, 4, 8}, 0) &&
                ejection[2] == h.wire.level_event(2000, {3, 4, 8}, 5), "dropper uses the item sound");
        const auto objects = h.engine->dump().level(level).entities;
        require(objects.size() == 1 && objects.front().kind == EntityKind::item &&
                objects.front().item().stack == ItemStack{items::arrow, 1}, "one loose arrow item");
    }
}
CIRCUIT_TEST("dispenser projectile empty clicks are visible once without directional smoke") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        constexpr BlockPos a{3, 4, 3}, b{3, 4, 7};
        fire(h, {place(a, blocks::dispenser(face)), place(b, blocks::dispenser(face, true))},
             {place(a.relative(Direction::west), blocks::redstone_block()),
              place(b.relative(Direction::west), blocks::redstone_block())});
        const std::vector kinds{h.packet("level_event"), h.packet("add_entity")};
        const auto events = h.selected(kinds);
        require(events.size() == 2 && std::ranges::count(events, h.wire.level_event(1001, {3, 4, 3}, 0)) == 1 &&
                std::ranges::count(events, h.wire.level_event(1001, {3, 4, 7}, 0)) == 1,
                "one click per empty machine");
        h.tick();
        require(h.selected(kinds).empty(), "no repeated click under continuous power");
    }
}

CIRCUIT_TEST("dispenser projectile splash damage links the potion and leaves the attacker absent") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool legacy = bundle.protocol == 769;
        const auto jar = official_jar(legacy ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host h(version, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const auto ctx = server::component_context(bundle, data->registries);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const auto potion = server::item_argument(
            R"(splash_potion[custom_data={probe:1b},potion_contents={potion:"minecraft:harming",custom_color:1122867}])",
            tables, h.wire.components(), ctx);
        require(potion && potion->stack.item == items::splash_potion, "the dispenser takes an intact potion");
        constexpr BlockPos pos{0, 0, 3};
        fire(h, {place(pos, blocks::dispenser(Direction::north)), InsertItem{pos, 0, potion->stack}},
             {place(pos.relative(Direction::south), blocks::redstone_block())});
        const auto& records = h.engine->events();
        const auto birth = std::ranges::find(records, TraceKind::entity_spawned, &TraceRecord::kind);
        require(birth != records.end(), "one launch");
        const auto body = h.engine->appearance(level, {birth->a}).value();
        require(body.kind == EntityKind::splash && body.splash().thrown->ownerless, "no nearby player as shooter");
        const auto& shot = *body.splash().thrown;
        const auto spawn = h.packet("add_entity"), metadata = h.packet("set_entity_data");
        const auto world = h.packet("level_event");
        const auto self = h.sessions.find(h.id)->number;
        auto frames = h.selected({spawn, metadata, world});
        std::erase_if(frames, [&](const auto& frame) {
            auto packet = protocol::open_packet(frame).value();
            return packet.id == metadata && packet.fields.varint().value() == self;
        });
        require(frames.size() == 5 && protocol::open_packet(frames[0])->id == spawn, "one bottle and both effects");
        const auto id = protocol::open_packet(frames.front())->fields.varint().value();
        const auto mark = h.wire.item_metadata(id, {h.item(items::splash_potion), 1, 0, potion->stack.components});
        require(frames[0] == h.wire.spawn_entity(id, {body.uuid.high, body.uuid.low}, legacy ? 99 : 100,
                    body.position, shot.pitch, shot.yaw, 0, 0, body.velocity) && frames[1] == mark &&
                frames[2] == h.wire.level_event(1002, {0, 0, 3}, 0) &&
                frames[3] == h.wire.level_event(2000, {0, 0, 3}, 2) && frames[4] == mark,
                "complete carried potion, directional smoke and repeated metadata");

        h.tick();
        const auto& events = h.engine->events();
        const auto hit = std::ranges::find(events, TraceKind::splash_hit, &TraceRecord::kind);
        require(hit != events.end(), "a direct hit on the nearby player");
        const auto p = hit->pos;
        const auto effects = h.selected({h.packet("damage_event"), h.packet("remove_entities"), world, h.packet("set_health")});
        const std::vector expected{h.wire.damage_event(self, 23, -1, id), h.wire.level_event(2007, {p.x, p.y, p.z}, 1122867),
                                   h.wire.remove_entities({id}), h.wire.set_health(14, 20, 5)};
        require(effects == expected, "indirect magic, potion break, removal and private health update");
    }
}

} // namespace
} // namespace circuit::test::avatar

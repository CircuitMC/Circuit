// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/arrow_effects.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <bit>

namespace circuit::test::avatar {
namespace {

std::shared_ptr<server::ServerData> arrows_for(const protocol::ComponentCodec& codec) {
    auto result = std::make_shared<server::ServerData>();
    auto data = std::make_shared<GameData>();
    data->arrow_effects_of = [&codec](const ItemStack& ammo) { return server::arrow_effects(codec, ammo); };
    result->registries = *server::synced_registries(codec.protocol());
    result->game = std::move(data);
    return result;
}

CIRCUIT_TEST("player arrow color follows the actual round on launch and on a new subscription") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(BundleRegistry::select_for_replay(version, portal_rules).value()->protocol);
        const auto speed = codec.with_potion({}, potions::id("minecraft:swiftness").value(), {}).value();
        const auto zero = ComponentPatch::make(codec.protocol(), {{codec.type_id("potion_contents").value(),
            protocol::Writer().u8(0).u8(1).i32(0).u8(0).u8(0).take()}}, {}, {});
        const ItemStack rounds[]{{items::spectral_arrow, 1}, {items::tipped_arrow, 1},
                                  {items::tipped_arrow, 1, 0, speed}, {items::tipped_arrow, 1, 0, zero}};
        for (const auto& ammo : rounds) {
            Host h(version, portal_rules, nullptr, 0, false, arrows_for(codec), false, 2, false, engine_under_test());
            h.join();
            h.tick();
            h.tick({SetPlayerSlot{player, hotbar_first, {items::bow, 1}}, SetPlayerSlot{player, offhand_slot, ammo},
                    place({0, 1, 4}, blocks::stone())});
            h.selected({});
            const EntityId id{h.engine->dump().next_entity_id};
            h.tick({PlayerBow{player, hotbar_first, 20, 0, 0, 4198}});
            const auto entity = h.engine->appearance(level, id);
            require(entity && entity->arrow().shot && entity->arrow().shot->projectile == ammo,
                    "the selected stack belongs to this arrow even after spending its last unit");
            const auto kind = ammo.item == items::spectral_arrow ? (codec.protocol() == 769 ? 116 : 118) : 6;
            const auto meta = h.packet("set_entity_data");
            const auto add = h.packet("add_entity");
            const auto first = h.selected({add, meta});
            const auto shot = std::ranges::find_if(first, [&](const Bytes& b) { return protocol::open_packet(b)->id == add; });
            require(shot != first.end(), "the weapon created a visible projectile");
            auto fields = protocol::open_packet(*shot)->fields;
            const auto number = fields.varint().value();
            (void)fields.i64().value();
            (void)fields.i64().value();
            require(fields.varint().value() == kind, "spectral and tipped projectile types");
            const auto updates = [&](const auto& packets) {
                std::vector<Bytes> result;
                for (const auto& b : packets) {
                    auto p = protocol::open_packet(b).value();
                    if (p.id == meta && p.fields.varint() == number) result.push_back(b);
                }
                return result;
            };
            server::Wire::ArrowData data;
            data.critical = true;
            if (ammo.components == speed) data.color = std::bit_cast<std::int32_t>(0xff33ebffu);
            if (ammo.components == zero) data.color = 0;
            const auto initial = h.wire.arrow_metadata(number, data);
            require(updates(first) == std::vector{initial, initial}, "metadata before and after the launch sound");
            for (int i = 0; i < 4 && !h.engine->entity(level, id)->arrow().in_ground; ++i) h.tick();
            require(h.engine->entity(level, id)->arrow().in_ground, "arrow lodged in the wall");
            server::Wire::ArrowData landing;
            landing.critical = false;
            landing.in_ground = true;
            require(updates(h.selected({meta})) == std::vector<Bytes>{h.wire.arrow_metadata(number, landing)},
                    "the impact preserves color without restating it");
            auto late = h.network.connect(codec.protocol());
            h.network.admit({late, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(late->id(), h.play("accept_teleportation").varint(1).take());
            h.tick();
            std::size_t cursor{};
            landing.critical.reset();
            landing.color = data.color;
            require(updates(h.selected(late->id(), cursor, {meta})) == std::vector<Bytes>{h.wire.arrow_metadata(number, landing)},
                    "late metadata carries the surviving tint once without the original critical bit");
        }
    }
}
CIRCUIT_TEST("player arrow fading notifies the old audience once before clearing the color") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host seed(version, portal_rules);
        seed.tick({ticket(7, {}, 1)});
        seed.tick({place({3, 1, 1}, blocks::stone())});
        auto state = seed.engine->dump();
        auto& e = state.level(level).entities.emplace_back(EntityKind::arrow);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {7, e.id.value};
        e.position = {2.96, 1.5, 1.5};
        e.tick_count = 604;
        e.arrow().in_ground = true;
        e.arrow().life = 598;
        auto& shot = e.arrow().shot.emplace();
        shot.owner = {17, 20};
        const auto& codec = seed.wire.components();
        const auto speed = codec.with_potion({}, potions::id("minecraft:swiftness").value(), {}).value();
        shot.projectile = {items::tipped_arrow, 1, 0, speed};
        Host h(version, portal_rules, &state, 0, false, arrows_for(codec), false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const auto add = h.selected({h.packet("add_entity")});
        require(add.size() == 1, "initially tinted arrow");
        const auto number = protocol::open_packet(add.front())->fields.varint().value();
        const std::vector kinds{h.packet("entity_event"), h.packet("set_entity_data")};
        auto late = h.network.connect(codec.protocol());
        h.network.admit({late, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(late->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        require(h.engine->entity(level, e.id)->arrow().shot->projectile.empty(), "the simulation removed the potion");
        const auto arrow = [&](std::vector<Bytes> packets) {
            std::erase_if(packets, [&](const Bytes& body) {
                auto p = protocol::open_packet(body).value();
                const auto id = p.id == kinds[0] ? p.fields.i32().value() : p.fields.varint().value();
                return id != number;
            });
            return packets;
        };
        server::Wire::ArrowData clear, current;
        clear.color = -1;
        current.in_ground = true;
        require(arrow(h.selected(kinds)) == std::vector{h.wire.entity_event(number, 0), h.wire.arrow_metadata(number, clear)},
                "status zero comes before the color reset");
        std::size_t cursor{};
        require(arrow(h.selected(late->id(), cursor, kinds)) == std::vector<Bytes>{h.wire.arrow_metadata(number, current)},
                "a new subscriber sees the current arrow without a historical effect");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(arrow(h.selected(kinds)).empty() && arrow(h.selected(late->id(), cursor, kinds)).empty(),
                "no repeat while waiting on this tick");
    }
}

} // namespace
} // namespace circuit::test::avatar

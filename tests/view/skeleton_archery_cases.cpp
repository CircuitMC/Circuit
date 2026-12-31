// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
using gameplay::EntityKind;

WorldDump range(const char* version, EntityKind kind, float health) {
    Host seed(version, portal_rules);
    seed.tick({ticket(7, {}, 1), SetDifficulty{2}, SetDayTime{18000}, place({0, -1, 0}, blocks::stone()),
               place({0, -1, 7}, blocks::stone())});
    auto state = seed.engine->dump();
    auto& inv = state.players.emplace_back();
    inv.player = player;
    auto& avatar = inv.avatar.emplace();
    avatar.position = spawn;
    avatar.game_mode = 0;
    avatar.living.health = health;
    auto& actor = state.level(level).entities.emplace_back(kind);
    actor.assign_spawn_id({state.next_entity_id++});
    actor.uuid = {99, 1};
    actor.seeded = actor.on_ground = true;
    actor.position = {.5, 0., 7.5};
    actor.tick_count = 1;
    if (kind == EntityKind::piglin) actor.mob().persistent = true;
    else actor.skeleton().persistent = true;
    return state;
}

CIRCUIT_TEST("skeleton bow release preserves the shooting hand, launch owner and first update order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int hand : {0, 1}) {
        auto scene = range(version, EntityKind::skeleton, 20);
        auto& actor = scene.level(level).entities.front().skeleton();
        UndeadProfile gear;
        gear.equipment[hand] = {items::bow, 1, 7};
        require(actor.loadout.set(gear), "bow in the chosen hand");
        actor.activity.target = player;
        actor.draw = actor.sight_ticks = 19;
        Host h(version, portal_rules, &scene, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const int add = h.packet("add_entity"), data = h.packet("set_entity_data");
        const auto first = h.selected({add, data});
        const auto born = std::ranges::find_if(first, [&](const auto& frame) { return protocol::open_packet(frame)->id == add; });
        require(born != first.end(), "one tracked archer");
        const auto owner = protocol::open_packet(*born)->fields.varint().value();
        const auto draw = protocol::Writer{}.varint(data).varint(owner).u8(8).varint(0).u8(1 + 2 * hand)
            .u8(9).varint(3).f32(20.f).u8(15).varint(0).u8(4).u8(255).take();
        require(std::ranges::count(first, draw) == 1, "one draw at tick twenty");
        h.tick();
        const auto sound = h.packet("sound"), move = h.packet("move_entity_pos_rot");
        const auto packets = h.selected({add, sound, data, move});
        const auto release = protocol::Writer{}.varint(data).varint(owner).u8(8).varint(0).u8(2 * hand).u8(255).take();
        const auto arrow = h.engine->entity(level, {2});
        require(arrow && arrow->kind == EntityKind::arrow && arrow->arrow().shot && arrow->arrow().shot->mob,
                "real archer projectile");
        const auto& shot = *arrow->arrow().shot;
        std::size_t appeared = packets.size(), heard = appeared, returned = appeared, movement = appeared;
        int number{};
        for (std::size_t i = 0; i < packets.size(); ++i) {
            auto packet = protocol::open_packet(packets[i]).value();
            if (packet.id == add) {
                require(appeared == packets.size(), "only one arrow");
                appeared = i;
                number = packet.fields.varint().value();
                require(packets[i] == h.wire.spawn_entity(number, {arrow->uuid.high, arrow->uuid.low}, 6,
                        arrow->position, shot.pitch, shot.yaw, 0, owner, arrow->velocity), "mob owner on spawn");
            } else if (packet.id == sound && packet.fields.varint() == (h.bundle.protocol == 769 ? 1294 : 1335)) {
                require(heard == packets.size() && packet.fields.varint() == 5, "one hostile bow sound");
                heard = i;
            } else if (packets[i] == release) returned = i;
            else if (packet.id == move && packet.fields.varint() == number) movement = i;
        }
        require(appeared < heard && heard < returned && returned < movement && movement < packets.size(),
                "launch, bow sound, release metadata, then relative arrow motion");
    }
}

bool contains(const Bytes& bytes, std::string_view word) {
    return std::ranges::search(bytes, std::as_bytes(std::span(word))).begin() != bytes.end();
}

CIRCUIT_TEST("lethal arrows name the piglin or wither skeleton on the death screen and in chat") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::piglin, EntityKind::wither_skeleton}) {
        auto scene = range(version, kind, 1);
        auto& entities = scene.level(level).entities;
        const bool piglin = kind == EntityKind::piglin;
        if (piglin) entities.front().mob().no_ai = true;
        else entities.front().skeleton().no_ai = true;
        auto& arrow = entities.emplace_back(EntityKind::arrow);
        arrow.assign_spawn_id({scene.next_entity_id++});
        arrow.uuid = {99, 2};
        arrow.position = {.5, .5, 4.25};
        arrow.velocity = {0, 0, -2};
        auto& shot = arrow.arrow().shot.emplace();
        shot.set_mob_owner({99, 1});
        shot.weapon = {piglin ? items::crossbow : items::bow, 1};
        shot.pickup_disabled = shot.has_origin = true;
        Host h(version, portal_rules, &scene, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        h.tick({PlayerMove{player, spawn, 0.f, 0.f, true}});
        const auto name = piglin ? "entity.minecraft.piglin" : "entity.minecraft.wither_skeleton";
        const auto uuid = protocol::Uuid{99, 1}.text();
        const auto packets = h.selected({h.packet("player_combat_kill"), h.packet("system_chat")});
        require(std::ranges::count_if(packets, [&](const auto& packet) {
            return contains(packet, "death.attack.arrow") && contains(packet, name) && contains(packet, uuid);
        }) == 2, "both messages carry the shooter's translated name and UUID");
    }
}

CIRCUIT_TEST("skeleton arrow attribution distinguishes a tracked stray from a stale shooter on lethal hits") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool stale : {false, true}) {
        auto scene = range(version, EntityKind::stray, 1);
        auto& entities = scene.level(level).entities;
        entities.front().skeleton().no_ai = true;
        auto& arrow = entities.emplace_back(EntityKind::arrow);
        arrow.assign_spawn_id({scene.next_entity_id++});
        arrow.uuid = {99, 2};
        arrow.position = {.5, .5, 4.25};
        arrow.velocity = {0, 0, -2};
        auto& shot = arrow.arrow().shot.emplace();
        shot.set_mob_owner({99, stale ? 31u : 1u});
        shot.weapon = {items::bow, 1};
        shot.pickup_disabled = shot.has_origin = true;
        require(arrow.set_arrow_damage(2.25), "lethal arrow");
        Host h(version, portal_rules, &scene, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        std::array<int, 3> ids{};
        for (const auto& packet : h.selected({h.packet("add_entity")})) {
            auto fields = protocol::open_packet(packet).value();
            const auto id = fields.fields.varint().value();
            const auto uuid = fields.fields.uuid().value();
            if (uuid.high == 99) ids.at(uuid.low) = id;
        }
        require(ids[1] && ids[2], "both bodies observed before impact");
        h.tick({PlayerMove{player, spawn, 0.f, 0.f, true}});
        const auto victim = h.sessions.find(h.id)->number;
        const auto packets = h.selected({h.packet("damage_event"), h.packet("player_combat_kill"),
                                         h.packet("system_chat"), h.packet("remove_entities")});
        const auto damage = h.wire.damage_event(victim, 0, stale ? -1 : ids[1], ids[2]);
        const auto injury = std::ranges::find(packets, damage);
        const auto retired = std::ranges::find(packets, h.wire.remove_entities({ids[2]}));
        require(injury < retired && retired != packets.end(), "show the direct projectile until impact");
        const auto source = stale ? "entity.minecraft.arrow" : "entity.minecraft.stray";
        const auto rendered = std::ranges::count_if(packets, [&](const auto& packet) {
            return contains(packet, "death.attack.arrow") && contains(packet, source);
        });
        require(rendered == 2, "same translated killer on the death screen and chat");
    }
}
} // namespace
} // namespace circuit::test::avatar

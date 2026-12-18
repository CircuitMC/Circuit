// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <algorithm>
#include <map>

namespace circuit::test::avatar {
namespace {
SpawnAnimal parent(AnimalSpecies species, double x, double z) {
    SpawnAnimal animal{.species = species, .position = {x, 0, z}, .in_love = 600};
    if (species == AnimalSpecies::chicken) animal.egg_lay_time = 6800;
    animal.controlled_cow = species == AnimalSpecies::cow;
    animal.controlled_livestock = !animal.controlled_cow;
    return animal;
}

CIRCUIT_TEST("one birth status reaches both current viewers on the acting parent's number before the young") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto other = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(other, h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(other, offset, {});
        std::vector<CommandBody> setup{SetGameRule{"doMobLoot", 0}};
        double z = 2.5;
        for (auto kind : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::chicken}) {
            setup.push_back(parent(kind, 0.5, z));
            setup.push_back(parent(kind, 2.5, z++));
        }
        h.tick(std::move(setup));
        const std::vector channels{h.packet("entity_event"), h.packet("add_entity")};
        const auto initial = h.selected(channels);
        require(initial.size() == 6 && initial == h.selected(other, offset, channels), "same adult identities");
        std::map<EntityId, int> ids;
        const auto adults = h.engine->dump();
        for (std::size_t i = 0; i != initial.size(); ++i) {
            const auto& e = adults.overworld().entities.at(i);
            auto packet = protocol::open_packet(initial[i]).value();
            require(packet.id == h.packet("add_entity"), "no status for a summoned parent");
            ids.emplace(e.id, packet.fields.varint().value());
        }
        for (unsigned turn = 2; turn <= 58; ++turn) h.tick();
        const auto family = h.selected(channels);
        require(family.size() == 6 && h.selected(other, offset, channels) == family, "both see three pairs");
        std::size_t n{};
        for (const auto& e : h.engine->events()) {
            if (e.kind != TraceKind::animal_bred) continue;
            const auto status = h.wire.entity_event(ids.at({e.a}), 18);
            require(family.at(n++) == status && status != h.wire.entity_event(ids.at({e.c}), 18),
                    "the second parent does not receive a status");
            const auto added = protocol::open_packet(family.at(n++)).value();
            require(added.id == h.packet("add_entity"), "the newborn follows the parent");
        }
        require(n == family.size(), "all packets correspond to committed births");
        h.tick();
        require(h.selected(channels).empty() && h.selected(other, offset, channels).empty(), "no delayed duplicate");
        h.network.leave(h.id);
        h.network.leave(other);
        h.tick();
        const auto save = h.engine->dump();
        Host restored(version, portal_rules, &save);
        restored.join();
        restored.tick();
        restored.tick();
        const auto fresh = restored.selected(channels);
        require(fresh.size() == 9 && std::ranges::all_of(fresh, [&](const auto& frame) {
                    return protocol::open_packet(frame)->id == restored.packet("add_entity");
                }), "all animals return without replaying the parent's status");
    }
}

CIRCUIT_TEST("birth rewards appear before the newborn but retain the higher entity number") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        const auto cow = AnimalSpecies::cow;
        h.tick({parent(cow, 0.5, 4.5), parent(cow, 2.5, 4.5), SetGameRule{"doMobLoot", 1}});
        const auto adults = h.selected({h.packet("add_entity")});
        require(adults.size() == 2, "two nearby adults");
        const auto second = protocol::open_packet(adults.back())->fields.varint().value();
        const bool modern = h.wire.orbs_are_entities();
        std::vector channels{h.packet("entity_event"), h.packet("set_entity_data"), h.packet("move_entity_pos"),
                             h.packet("set_entity_motion"), h.packet("bundle_delimiter"), h.packet("add_entity")};
        if (!modern) channels.push_back(h.packet("add_experience_orb"));
        for (unsigned turn = 2; turn < 58; ++turn) h.tick();
        require(h.selected(channels).empty(), "no premature status, appearance or movement");
        h.tick();
        const auto live = h.engine->dump();
        const auto& bodies = live.overworld().entities;
        require(bodies.size() == 4 && bodies[2].kind == EntityKind::cow && bodies[3].kind == EntityKind::experience_orb &&
                    bodies[2].position == bodies[3].position, "two linked spawns after the parents");
        const auto& e = bodies[3];
        const auto child = second + 1, reward = child + 1;
        const auto type = protocol::ContentTables::for_protocol(h.bundle.protocol)->entity_type("minecraft:experience_orb").value();
        const auto xp = modern ? h.wire.spawn_entity(reward, {e.uuid.high, e.uuid.low}, type, e.position, 0, 0, 0, 0, e.velocity)
                               : h.wire.experience_orb(reward, {}, type, e.position, e.orb().experience);
        const auto extra = modern ? h.wire.orb_metadata(reward, e.orb().experience) : h.wire.entity_motion(reward, e.velocity);
        const auto meta = protocol::Writer().varint(h.packet("set_entity_data")).varint(child)
            .u8(9).u8(3).f32(10).u8(16).u8(8).u8(1).u8(255).take();
        const auto moved = [&](int id) {
            return protocol::Writer().varint(h.packet("move_entity_pos")).varint(id).i16(0).i16(0).i16(0).boolean(false).take();
        };
        const Bytes delimiter{std::byte{0}};
        const auto& calf = bodies[2];
        const auto spawn = h.wire.spawn_entity(child, {calf.uuid.high, calf.uuid.low}, 28, calf.position, 0, 0, 0, 0, {});
        std::vector<Bytes> expected{h.wire.entity_event(second, 18), delimiter, xp, extra, delimiter,
                                    delimiter, spawn, meta, delimiter, moved(reward)};
        if (modern) expected.push_back(extra);
        expected.push_back(moved(child));
        expected.push_back(meta);
        require(h.selected(channels) == expected, "two complete bundles before either repeated metadata");
        h.tick();
        const auto next = h.selected({h.packet("set_entity_data"), h.packet("entity_event")});
        require(std::ranges::find(next, extra) == next.end(), "the orb value is not repeated again on the next tick");
    }
}
} // namespace
} // namespace circuit::test::avatar

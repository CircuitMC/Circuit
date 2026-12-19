// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
struct Pasture : Host {
    net::ConnId bob{};
    std::size_t offset{};
    int sheep{};
    std::vector<int> kinds{packet("sound_entity"), packet("add_entity"), packet("entity_event"),
                           packet("set_entity_data"), packet("container_set_slot"), packet("block_changed_ack")};
    Pasture(const char* version, std::string_view rules = portal_rules,
            const runtime::EngineFactory& factory = runtime::server_engine_factory(), bool creative = false,
            view::ChunkProjection camera = view::ChunkProjection::current)
        : Host(version, rules, nullptr, creative ? 1 : 0, true, {}, false, 2, false, factory,
               std::numeric_limits<std::size_t>::max(), camera) {
        join();
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        tick();
        drain();
    }
    void drain() {
        selected({});
        selected(bob, offset, {});
    }
    void prepare(std::vector<CommandBody> setup) {
        tick(std::move(setup));
        const auto adds = selected({packet("add_entity")});
        require(adds.size() == 1 && adds == selected(bob, offset, {packet("add_entity")}), "one known sheep");
        sheep = protocol::open_packet(adds.front())->fields.varint().value();
    }
    void interact(int hand) {
        input(play("interact").varint(sheep).varint(0).varint(hand).boolean(false).take());
    }
    void check(bool owner, bool audible, int hand, bool broken, bool slot, bool dispenser = false, bool cleared = false) {
        auto packets = owner ? selected(kinds) : selected(bob, offset, kinds);
        std::erase_if(packets, [&](const auto& body) {
            auto p = protocol::open_packet(body).value();
            return p.id == packet("set_entity_data") && p.fields.varint().value() != sheep;
        });
        auto i = std::size_t{};
        if (audible) require(packets.at(i++) == wire.shear_sound(sheep, dispenser, 0), "one sound before wool");
        const auto count = std::ranges::count(engine->events(), TraceKind::entity_spawned, &TraceRecord::kind);
        require(count >= 1 && count <= 3, "a wool drop per committed spawn");
        for (int j = 0; j < count; ++j)
            require(protocol::open_packet(packets.at(i++))->id == packet("add_entity"), "wool before tool damage");
        if (broken)
            require(packets.at(i++) == wire.entity_event(sessions.find(id)->number, 47 + hand), "the correct hand broke");
        auto metadata = protocol::Writer().varint(packet("set_entity_data")).varint(sheep).u8(17).u8(0).u8(16).u8(255).take();
        require(packets.at(i++) == metadata, "shorn before inventory changes");
        if (slot && owner) {
            auto p = protocol::open_packet(packets.at(i++)).value();
            require(p.id == packet("container_set_slot") && p.fields.varint().value() == 0, "personal inventory");
            p.fields.varint().value();
            require(p.fields.i16().value() == (hand ? 45 : 36) && p.fields.varint().value() == (broken || cleared ? 0 : 1),
                    "the operator's tool slot");
        }
        require(i == packets.size(), "no additional feedback, shared slot or block acknowledgement");
    }
};

CIRCUIT_TEST("a shearing sound has a strict sixteen block radius while a broken tool follows the player") {
    for (auto version : releases) for (const auto& [x, audible] : {
            std::pair{"16.499", true}, {"16.5", false}, {"16.501", false}, {"28.5", false}})
        for (int hand : {0, 1}) {
            Pasture h(version);
            h.command(std::string("tp Bob ") + x + " 0 2.5");
            h.tick();
            h.network.receive(h.bob, h.play("accept_teleportation").varint(2).take());
            h.tick();
            require(h.sessions.find(h.bob)->position == Vec3{std::stod(x), 0, 2.5}, "actual witness position");
            const auto slot = static_cast<std::uint8_t>(hand ? 45 : 36);
            const auto other = static_cast<std::uint8_t>(81 - slot);
            h.prepare({SetPlayerSlot{player, slot, {items::shears, 1, 237}},
                       SetPlayerSlot{player, other, {items::shears, 1, 6}},
                       SpawnAnimal{AnimalSpecies::sheep, {0.5, 0, 2.5}}});
            h.interact(hand);
            h.interact(hand);
            h.tick();
            h.check(true, true, hand, true, true);
            h.check(false, audible, hand, true, false);
            require(h.engine->player(player)->slots[other] == ItemStack{items::shears, 1, 6}, "the opposite tool survived");
            h.interact(1 - hand);
            h.tick();
            require(h.selected(h.kinds).empty() && h.selected(h.bob, h.offset, h.kinds).empty(), "cannot shear twice");
        }
}

CIRCUIT_TEST("nonbreaking and creative shearing never borrow breakage from an adjacent command") {
    for (auto version : releases) for (auto factory : {runtime::server_engine_factory(), runtime::strict_engine_factory(),
                                                       oracle::oracle_engine_factory()}) for (bool creative : {false, true}) {
        Pasture h(version, portal_rules, factory, creative);
        h.prepare({SetPlayerSlot{player, 36, {items::shears, 1}}, SpawnAnimal{AnimalSpecies::sheep, {0.5, 0, 2.5}}});
        h.interact(0);
        h.tick({SetPlayerSlot{player, 36, {}}});
        h.check(true, true, 0, false, true, false, true);
        h.check(false, true, 0, false, false);
    }
}

CIRCUIT_TEST("a dispenser emits a block category sound on the sheep and no player breakage") {
    for (auto version : releases) {
        Pasture h(version);
        const BlockPos device{1, 0, 2};
        h.prepare({place(device, blocks::dispenser(Direction::east)),
                   InsertItem{device, 0, {items::shears, 1, 237}}, SpawnAnimal{AnimalSpecies::sheep, {2.5, 0, 2.5}},
                   place({0, 0, 2}, blocks::redstone_block())});
        for (int i = 0; i < 2; ++i) h.tick();
        h.drain();
        h.tick();
        h.check(true, true, 0, false, false, true);
        h.check(false, true, 0, false, false, true);
    }
}

CIRCUIT_TEST("a legacy observer or a rejected sheep use receives no shearing sound or broken tool") {
    for (auto version : releases) for (auto rules : {player_rules, portal_rules}) for (int age : {-200, 0}) {
        const bool legacy = rules == portal_rules && age == 0;
        Pasture h(version, rules, runtime::server_engine_factory(), false,
                  legacy ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
        h.prepare({SpawnAnimal{AnimalSpecies::sheep, {0.5, 0, 2.5}, age}, SetPlayerSlot{player, 36, {items::shears, 1, 237}}});
        h.tick({PlayerUseAnimal{player, {1}, 0, true}});
        const std::vector kinds{h.packet("sound_entity"), h.packet("entity_event")};
        require(h.selected(kinds).empty() && h.selected(h.bob, h.offset, kinds).empty(), "no transient feedback");
        require(h.engine->dump().level(level).entities.front().animal().sheared == legacy, "the simulation uses its own rules");
    }
}
} // namespace
} // namespace circuit::test::avatar

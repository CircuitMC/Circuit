// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {

WorldDump witnesses() {
    WorldDump initial{};
    initial.next_entity_id = 1;
    initial.entity_namespace = ns;
    auto& observer = initial.players.emplace_back();
    observer.player = {2, 6};
    auto& body = observer.avatar.emplace();
    body.position = {3.5, 0, .5};
    body.game_mode = 1;
    return initial;
}

struct Contact : Host {
    net::ConnId peer{};
    std::size_t offset{};
    const bool old = bundle.protocol == 769;

    Contact(const char* version, const WorldDump& state)
        : Host(version, portal_rules, &state, 0, false, {}, false, 2, false, engine_under_test()) {
        join();
        const auto observer = network.connect(bundle.protocol);
        peer = observer->id();
        network.admit({observer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(peer, play("accept_teleportation").varint(1).take());
        tick({SetGameRule{"randomTickSpeed", 0}});
    }
    BlockState pot(std::string_view name, int fill = 0) const {
        const auto block = registry::find_block(bundle.schema.content_release, name).value();
        const std::array props{registry::Property{"level", std::to_string(fill)}};
        return BlockState::registered(fill ? registry::state_of(block, props).value() : registry::block(block).default_state);
    }
    void sound(const Bytes& frame, int holder, int category, float volume, float lo, float hi) const {
        auto input = protocol::open_packet(frame).value();
        auto& in = input.fields;
        const bool item = category == 8;
        require(input.id == packet("sound") && in.varint() == holder && in.varint() == category &&
                in.i32() == 4 && in.i32() == (item ? 4 : 0) && in.i32() == (item ? 20 : 4) && in.f32() == volume,
                "sound holder, category, feet and volume");
        const auto pitch = in.f32().value();
        require(pitch >= lo && pitch <= hi && in.remaining() == 8, "pitch followed by the seed");
    }
};

CIRCUIT_TEST("cauldron contact sends player damage, pain to witnesses, heat and the dry vertical impulse") {
    constexpr BlockPos cell{};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Contact h(version, witnesses());
        const auto owner = h.sessions.find(h.id)->number;
        h.selected({});
        h.selected(h.peer, h.offset, {});
        h.tick({place(cell, h.pot("lava_cauldron"))});
        const std::vector<int> events{h.packet("damage_event"), h.packet("sound"), h.packet("set_entity_motion")};
        const auto self = h.selected(events);
        const auto peer = h.selected(h.peer, h.offset, events);
        require(self.size() == 3 && peer.size() == 4 && self.front() == h.wire.damage_event(owner, 24) &&
                self.back() == h.wire.entity_motion(owner, {0, -.0784, 0}), "one lava wound and one impulse");
        require(peer[0] == self[0] && peer[2] == self[1] && peer[3] == self[2], "same heat and motion for both players");
        h.sound(peer[1], h.old ? 1139 : 1179, 7, 1, .8f, 1.2f);
        h.sound(self[1], h.old ? 599 : 612, 7, .4f, 2, 2.4f);

        h.tick({place(cell, h.pot("powder_snow_cauldron", 3))});
        const std::vector<int> quench{h.packet("sound"), h.packet("block_update")};
        const auto cooled = h.selected(quench);
        require(h.engine->block(level, cell) == h.pot("water_cauldron", 2) &&
                cooled == h.selected(h.peer, h.offset, quench) && cooled.size() == (h.old ? 1u : 2u) &&
                protocol::open_packet(cooled.back())->id == h.packet("block_update"), "snow converts to water after the sound");
        if (!h.old) h.sound(cooled.front(), 617, 7, .7f, 1.2f, 2);
        h.tick();
        require(h.selected(quench).empty() && h.selected(h.peer, h.offset, quench).empty(), "no replay after cooling");
    }
}

CIRCUIT_TEST("cauldron contact retires a scalded drop before its ambient sound for all viewers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host initial(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        initial.tick({ticket(7, {}, 0)});
        initial.tick({SpawnItem{{.5, .5, 2.5}, {}, {items::stone, 1}, 32767, 0, true, true}});
        auto state = initial.engine->dump();
        require(state.level(level).entities.size() == 1, "one item loaded before the players join");
        state.level(level).entities.at(0).item().health = 4;
        Contact h(version, state);
        const auto adds = h.selected({h.packet("add_entity")});
        int drop = 0;
        for (const auto& frame : adds) {
            auto in = protocol::open_packet(frame).value();
            const auto number = in.fields.varint().value();
            if (number != h.sessions.find(h.peer)->number) drop = number;
        }
        require(drop != 0, "one tracked stone before heating");
        h.selected(h.peer, h.offset, {});
        h.tick({place({0, 0, 2}, h.pot("lava_cauldron"))});
        const std::vector<int> events{h.packet("remove_entities"), h.packet("sound")};
        const auto frames = h.selected(events);
        require(frames.size() == 2 && frames[0] == h.wire.remove_entities({drop}) &&
                frames == h.selected(h.peer, h.offset, events), "tracked drop retired before ambient burn");
        h.sound(frames[1], h.old ? 599 : 612, 8, .4f, 2, 2.4f);
        h.tick();
        require(h.selected(events).empty() && h.selected(h.peer, h.offset, events).empty(), "one destruction");
    }
}
} // namespace
} // namespace circuit::test::avatar

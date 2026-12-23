// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"

namespace circuit::test {
namespace {
CIRCUIT_TEST("firework rocket metadata preserves the launched stack, angle and ambient category") {
    using protocol::Writer;
    for (int version : {769, 772}) {
        const bool early = version == 769;
        const server::Wire wire(version, {});
        const auto meta = early ? 0x5d : 0x5c;
        const auto rocket = early ? 1163 : 1192;
        const auto plain = Writer{}.varint(meta).varint(19).u8(8).varint(7).varint(3)
            .varint(rocket).varint(0).varint(0).u8(255).take();
        require(wire.firework_metadata(19, {rocket, 3}, false) == plain, "hand launch takes a copy before debit");
        const std::uint16_t type = early ? 56 : 60;
        const auto data = Writer{}.u8(1).varint(1).varint(0).varint(1).i32(11732697)
            .varint(0).boolean(false).boolean(false).take();
        const auto patch = contracts::ComponentPatch::make(version, {{type, data}}, {}, {});
        const auto angle = Writer{}.varint(meta).varint(33).u8(8).varint(7).varint(1).varint(rocket).varint(1)
            .varint(0).varint(type).u8(1).varint(1).varint(0).varint(1).i32(11732697)
            .varint(0).boolean(false).boolean(false).u8(10).varint(8).boolean(true).u8(255).take();
        require(wire.firework_metadata(33, {rocket, 1, 0, patch}, true) == angle,
                "one star then the angled flag, no attached player");
        const auto expected = Writer{}.varint(early ? 0x6f : 0x6e).varint(early ? 536 : 549).varint(8)
            .i32(4).i32(-468).i32(16).f32(3.f).f32(1.f).i64(77).take();
        require(wire.firework_launch(4, -468, 16, 77) == expected, "first flight turn");
    }
}
} // namespace
} // namespace circuit::test

namespace circuit::test::avatar {
namespace {
std::shared_ptr<server::ServerData> rocket_data(const char* version) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return {};
    return std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
}

struct Display : Host {
    net::ConnId observer;
    std::size_t offset{};
    int serial{};
    Display(const char* version, const std::shared_ptr<server::ServerData>& data, std::uint8_t mode = 0)
        : Host(version, portal_rules, nullptr, mode, false, data, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        observer = peer->id();
        network.admit({peer, {protocol::Uuid{4, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(observer, play("accept_teleportation").varint(1).take());
        tick();
    }
    void equip(std::uint8_t slot, ItemStack stack) {
        tick({place({0, 0, 2}, blocks::stone()), SetPlayerSlot{player, slot, stack}});
        clear();
    }
    void clear() {
        selected({});
        selected(observer, offset, {});
    }
    void launch(bool alternate = false) {
        input(play("use_item_on").varint(alternate).position({0, 0, 2}).varint(1)
                  .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(++serial).take());
    }
    int entered(bool peer, int count, bool spent) {
        const auto birth = packet("add_entity"), metadata = packet("set_entity_data"), slot = packet("container_set_slot");
        const auto frames = selected(peer ? observer : id, peer ? offset : read, {birth, metadata, slot});
        int number = 0, copies = 0, changes = 0;
        for (const auto& bytes : frames) {
            auto frame = protocol::open_packet(bytes).value();
            if (frame.id == birth) {
                require(!number && !changes, "one birth precedes the slot update");
                number = frame.fields.varint().value();
                frame.fields.uuid().value();
                require(frame.fields.varint().value() == 51, "firework entity type");
            } else if (frame.id == metadata && number &&
                       bytes == wire.firework_metadata(number, {item(items::firework_rocket), count}, false)) {
                ++copies;
            } else if (frame.id == slot) ++changes;
        }
        require(number > 0 && copies == 2 && changes == (!peer && spent),
                "the owner and observer see the full stack twice and only the owner pays");
        return number;
    }
};

CIRCUIT_TEST("firework hand launches preserve the full opening stack in survival and creative") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = rocket_data(version);
        if (!data) continue;
        for (bool creative : {false, true}) {
            Display h(version, data, creative);
            const std::uint8_t slot = creative ? offhand_slot : hotbar_first;
            h.equip(slot, {items::firework_rocket, 3});
            h.launch(creative);
            h.tick();
            h.entered(false, 3, !creative);
            h.entered(true, 3, !creative);
            require(h.engine->player(player)->slots[slot].count == (creative ? 3 : 2), "hand count after launch");
            const auto born = h.engine->appearance(level, {1});
            require(born && born->position == Vec3{.5, 1.15, 2.5} && born->rocket().owner == player &&
                    !born->rocket().angled && born->rocket().projectile.count == 3, "face offset and owner");
        }
    }
}

CIRCUIT_TEST("firework frozen launch validates receipts, preserves visibility and closes once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = rocket_data(version);
        if (!data) continue;
        Display h(version, data);
        h.equip(45, {items::firework_rocket, 1});
        const auto initial = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        auto closed = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.launch(true);
        h.sessions.process(h.network, h.out, *closed);
        const auto inputs = h.queue.drain();
        require(inputs.size() == 1 && contracts::holds_alternative<PlayerUse>(inputs.front().body) &&
                contracts::get<PlayerUse>(inputs.front().body).launch_only, "only an eligible hand use enters the frozen prefix");
        const auto receipt = h.engine->apply_command_prefix(inputs);
        require(receipt.slots.size() == 1 && receipt.slots.front().value.empty() &&
                receipt.hand_fireworks.size() == 1 && !receipt.hand_fireworks.front().rocket().life,
                "one launch with no physics");
        const auto refuse = [&](auto edit) {
            auto bad = receipt;
            edit(bad);
            bool rejected = false;
            try { h.sessions.commit_prefix(inputs, bad); }
            catch (const std::logic_error&) { rejected = true; }
            require(rejected, "a malformed receipt never publishes a partial launch");
        };
        refuse([](auto& r) { r.hand_fireworks.clear(); });
        refuse([](auto& r) { ++r.hand_fireworks.front().rocket().owner.lo; });
        refuse([](auto& r) { r.hand_fireworks.front().rocket().angled = true; });
        refuse([](auto& r) { ++r.events.at(2).c; });
        refuse([](auto& r) { ++r.events.back().c; });
        h.sessions.commit_prefix(inputs, receipt);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        h.entered(false, 1, true);
        h.entered(true, 1, true);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        require(h.selected({h.packet("add_entity"), h.packet("sound"), h.packet("container_set_slot")}).empty(),
                "a repeated frozen publication stays quiet");
        h.network.leave(h.id);
        h.join();
        h.read = 0;
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        const auto& uuid = receipt.hand_fireworks.front().uuid;
        int appearances = 0;
        for (const auto& frame : h.selected({h.packet("add_entity"), h.packet("sound")})) {
            auto opened = protocol::open_packet(frame).value();
            require(opened.id != h.packet("sound"), "the launch sound waits for flight");
            opened.fields.varint().value();
            if (opened.fields.uuid().value() == protocol::Uuid{uuid.high, uuid.low}) ++appearances;
        }
        require(appearances == 1, "the reconnect sees the reserved rocket identity once");
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        int cues = 0;
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& bytes : h.selected({h.packet("add_entity"), h.packet("sound")})) {
                auto frame = protocol::open_packet(bytes).value();
                require(frame.id != h.packet("add_entity"), "no duplicate birth on closure");
                if (frame.fields.varint().value() == (h.bundle.protocol == 769 ? 536 : 549)) ++cues;
            }
            if (!pass) h.tick();
        }
        require(cues == 1 && h.engine->player(player)->slots[45].empty(), "one sound on the first movement and one debit");
    }
}

CIRCUIT_TEST("firework rockets and arrows can share a crossbow volley") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = rocket_data(version);
        if (!data) continue;
        Display h(version, data);
        const auto ctx = server::component_context(h.bundle, data->registries);
        const auto ammo = server::item_argument("crossbow[charged_projectiles=[{id:arrow},{id:firework_rocket,count:2}]]",
            *protocol::ContentTables::for_protocol(h.bundle.protocol), h.wire.components(), ctx).value();
        h.equip(36, ammo.stack);
        h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        h.tick();
        for (bool peer : {false, true}) {
            const auto birth = h.packet("add_entity"), metadata = h.packet("set_entity_data");
            const auto bag = h.packet("container_set_content"), sound = h.packet("sound");
            const auto packets = h.selected(peer ? h.observer : h.id, peer ? h.offset : h.read, {birth, metadata, bag, sound});
            int shots = 0, launches = 0, rocket = 0, copies = 0, inventory = 0;
            for (const auto& bytes : packets) {
                auto frame = protocol::open_packet(bytes).value();
                if (frame.id == sound) {
                    if (frame.fields.varint().value() == (h.bundle.protocol == 769 ? 406 : 408)) ++shots;
                } else if (frame.id == birth) {
                    require(++launches == shots, "each projectile follows its own firing cue");
                    const auto number = frame.fields.varint().value();
                    frame.fields.uuid().value();
                    if (frame.fields.varint().value() == 51) rocket = number;
                } else if (frame.id == bag) ++inventory;
                else if (rocket && bytes == h.wire.firework_metadata(rocket, {h.item(items::firework_rocket), 2}, true)) {
                    require(peer || inventory == copies, "repeat the angle only after the owner's inventory");
                    ++copies;
                }
            }
            require(shots == 2 && launches == 2 && copies == 2 && inventory == !peer, "one complete mixed discharge");
        }
        const auto feet = h.engine->player(player)->avatar->position;
        const auto arrow = h.engine->appearance(level, {1});
        const auto rocket = h.engine->appearance(level, {2});
        require(arrow && rocket && arrow->kind == gameplay::EntityKind::arrow &&
                rocket->kind == gameplay::EntityKind::firework_rocket &&
                arrow->position.y == (feet.y + 1.62f) - .1f && rocket->position.y == (feet.y + 1.62f) - .15f,
                "each projectile starts at its own offset below the standing eye");
        const auto held = h.engine->player(player)->slots[36];
        require(held.damage == 4 && data->game->charged_projectiles_of(held.components)->empty(),
                "one arrow and one rocket consume four durability");
    }
}

CIRCUIT_TEST("firework blast sends status before the owner's injury and removes its source afterwards") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = rocket_data(version);
        if (!data) continue;
        Host h(version, portal_rules, nullptr, 0, false, data, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const std::uint16_t type = h.bundle.protocol == 769 ? 56 : 60;
        const auto star = protocol::Writer{}.u8(1).varint(1).varint(0).varint(1).i32(11732697)
            .varint(0).boolean(false).boolean(false).take();
        ItemStack rocket{items::firework_rocket, 1};
        rocket.components = ComponentPatch::make(h.bundle.protocol, {{type, star}}, {}, {});
        ItemStack bow{items::crossbow, 1};
        bow.components = data->game->with_charged_projectiles({}, std::span{&rocket, 1}).value();
        h.tick({place({0, 1, 3}, blocks::stone()), SetPlayerSlot{player, 36, bow}});
        h.selected({});
        h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        for (int i = 0; i < 4; ++i) h.tick();
        const auto birth = h.packet("add_entity");
        const auto frames = h.selected({birth, h.packet("entity_event"), h.packet("damage_event"),
                                        h.packet("remove_entities"), h.packet("game_event")});
        require(!frames.empty() && protocol::open_packet(frames.front())->id == birth, "initial rocket appearance");
        const auto number = protocol::open_packet(frames.front())->fields.varint().value();
        const auto self = h.sessions.find(h.id)->number;
        const auto index = [&](const Bytes& expected) {
            const auto it = std::ranges::find(frames, expected);
            require(it != frames.end(), "missing blast packet");
            return it - frames.begin();
        };
        const auto burst = index(h.wire.entity_event(number, 17));
        const auto damage = index(h.wire.damage_event(self, 15, self, number));
        const auto gone = index(h.wire.remove_entities({number}));
        require(burst < damage && damage < gone && std::ranges::count(frames, h.wire.entity_event(number, 17)) == 1 &&
                std::ranges::find(frames, h.wire.game_event(6, 0)) == frames.end() &&
                h.engine->player(player)->avatar->living.health < 20, "one explosion, no arrow hit cue");
    }
}
} // namespace
} // namespace circuit::test::avatar

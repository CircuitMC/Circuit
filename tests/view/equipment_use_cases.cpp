// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/item_argument.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <array>
#include <span>

namespace circuit::test::avatar {
namespace {
using Slots = std::array<ItemStack, player_slots>;

struct Dressing : Host {
    net::ConnId observer{};
    std::size_t offset{};
    int sequence{};
    std::vector<int> replies{packet("sound"), packet("container_set_content"), packet("container_set_slot"),
                             packet("block_changed_ack")};

    Dressing(const char* version, bool creative, std::shared_ptr<const server::ServerData> data = {}, bool commands = false)
        : Host(version, portal_rules, nullptr, creative, commands, data, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        observer = peer->id();
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(observer, play("accept_teleportation").varint(1).take());
        tick();
    }
    void setup(const Slots& slots) {
        std::vector<CommandBody> commands;
        for (std::uint8_t i = 5; i < player_slots; ++i)
            if (!slots[i].empty()) commands.emplace_back(SetPlayerSlot{player, i, slots[i]});
        tick(std::move(commands));
        require(engine->player(player)->slots == slots, "initial equipment");
        selected({});
        selected(observer, offset, {});
    }
    void use(bool offhand) {
        input(play("use_item").varint(offhand).varint(++sequence).f32(0).f32(0).take());
    }
    server::WireStack convert(const ItemStack& s) const {
        if (s.empty()) return {};
        return {item(s.item), s.count, s.damage, s.components};
    }
    void heard(const Bytes& frame, const ItemStack& worn) const {
        auto expected = wire.equipment_sound(worn, spawn, 0);
        expected.resize(expected.size() - 8);
        require(frame.size() == expected.size() + 8 &&
                std::ranges::equal(expected, std::span{frame}.first(expected.size())), "sound holder, audience and feet");
    }
    int menu(const Bytes& frame, const Slots& slots, int changed = -1) const {
        auto packet = protocol::open_packet(frame).value();
        require(packet.fields.varint() == 0, "personal menu");
        const auto state = packet.fields.varint().value();
        if (changed < 0) {
            std::vector<server::WireStack> all;
            for (const auto& stack : slots) all.push_back(convert(stack));
            require(frame == wire.container_content(0, state, all, {}), "exact intermediate equipment and hands");
        } else {
            require(frame == wire.container_slot(0, state, changed, convert(slots.at(changed))), "one creative copy slot");
        }
        return state;
    }
};

CIRCUIT_TEST("equipment use delivers each accepted exchange in a batch and one final observed outfit") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool off : {false, true}) {
        Dressing h(version, false);
        Slots slots{};
        const auto hand = off ? offhand_slot : hotbar_first;
        slots[hand] = {items::iron_helmet, 1};
        slots[5] = {items::golden_helmet, 1};
        h.setup(slots);
        for (int i = 0; i < 3; ++i) h.use(off);
        h.tick();
        const auto actor = h.selected(h.replies);
        const auto other = h.selected(h.observer, h.offset, {h.packet("sound"), h.packet("set_equipment")});
        require(actor.size() == 7 && other.size() == 4 && actor.back() == h.wire.block_changed_ack(3),
                "three private menus, three sounds and one acknowledgement");
        int state{};
        for (int i = 0; i < 3; ++i) {
            std::swap(slots[hand], slots[5]);
            const auto& sound = actor.at(2 * i);
            h.heard(sound, slots[5]);
            require(sound == other.at(i), "both listeners hear the same random seed");
            const int now = h.menu(actor.at(2 * i + 1), slots);
            require(!i || now == ((state + 1) & 32767), "one state increment per successful swap");
            state = now;
        }
        const std::array<std::pair<std::uint8_t, server::WireStack>, 2> changes{{
            {static_cast<std::uint8_t>(off), h.convert(slots[hand])}, {5, h.convert(slots[5])}}};
        require(other.back() == h.wire.set_equipment(h.sessions.find(h.id)->number, changes) &&
                h.engine->player(player)->slots == slots, "one net hand and armor update");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected(h.replies).empty() && h.selected(h.observer, h.offset, h.replies).empty(),
                "publishing an unchanged step cannot repeat a swap");
    }
}

ItemStack stackable(int protocol, bool pig_only = false) {
    protocol::Writer value;
    value.varint(4).varint(71).boolean(false).boolean(false).boolean(pig_only);
    if (pig_only) value.varint(2).varint(protocol == 769 ? 94 : 95);
    value.boolean(true).boolean(true).boolean(true);
    if (protocol == 772) value.boolean(false).boolean(false).varint(1298);
    return {items::stone, 3, 0, ComponentPatch::make(protocol, {{28, value.take()}}, {}, {})};
}

CIRCUIT_TEST("equipment use splits wearable stacks and distinguishes creative copies and the newer entity filter") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool creative : {false, true})
        for (bool pig_only : {false, true}) {
            Dressing h(version, creative);
            Slots slots{};
            slots[hotbar_first] = stackable(h.bundle.protocol, pig_only);
            slots[5] = {items::iron_helmet, 1};
            h.setup(slots);
            h.use(false);
            h.tick();
            const auto actor = h.selected(h.replies);
            const auto other = h.selected(h.observer, h.offset, h.replies);
            require(!actor.empty() && actor.back() == h.wire.block_changed_ack(1), "the use is acknowledged");
            if (pig_only && h.bundle.protocol == 772) {
                require(actor.size() == 1 && other.empty() && h.engine->player(player)->slots == slots,
                        "an excluded player cannot equip or emit feedback");
                continue;
            }
            slots[37] = slots[5];
            slots[5] = slots[36];
            slots[5].count = 1;
            if (!creative) --slots[36].count;
            require(h.engine->player(player)->slots == slots && actor.size() == (creative ? 4U : 3U) &&
                    other == std::vector<Bytes>{actor.front()}, "one copied piece and the previous helmet in the hotbar");
            h.heard(actor.front(), slots[5]);
            if (creative) {
                const auto first = h.menu(actor[1], slots, 5);
                require(h.menu(actor[2], slots, 37) == ((first + 1) & 32767), "copies resend changed slots in order");
            } else h.menu(actor[1], slots);
        }
}

CIRCUIT_TEST("equipment use leaves an overflowing old piece in the world only in survival") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool creative : {false, true}) {
        Dressing h(version, creative);
        Slots slots{};
        for (int i = 9; i < 45; ++i) slots[i] = {items::dirt, 64};
        slots[offhand_slot] = stackable(h.bundle.protocol);
        slots[5] = {items::iron_helmet, 1};
        h.setup(slots);
        h.use(true);
        h.tick();
        h.replies.push_back(h.packet("add_entity"));
        const auto actor = h.selected(h.replies);
        const auto other = h.selected(h.observer, h.offset, h.replies);
        slots[5] = slots[offhand_slot];
        slots[5].count = 1;
        if (!creative) --slots[offhand_slot].count;
        require(h.engine->player(player)->slots == slots && actor.size() == (creative ? 3U : 4U) &&
                other.size() == (creative ? 1U : 2U) && actor.front() == other.front() &&
                actor.back() == h.wire.block_changed_ack(1), "sound and successful replacement");
        h.heard(actor.front(), slots[5]);
        if (creative) h.menu(actor[1], slots, 5);
        else {
            require(protocol::open_packet(actor[1])->id == h.packet("add_entity") &&
                    protocol::open_packet(other[1])->id == h.packet("add_entity"), "old piece precedes the menu");
            h.menu(actor[2], slots);
        }
    }
}

CIRCUIT_TEST("equipment use resolves a player tag and transmits the stack's inline sound") {
    for (bool member : {false, true}) {
        auto config = std::make_shared<server::ServerData>();
        config->registries = *server::synced_registries(772);
        auto data = std::make_shared<GameData>();
        if (member) data->player_type_tags.insert("test:wearers");
        config->game = data;
        Dressing h("java-1.21.8", false, config);
        const auto body = protocol::Writer{}.varint(4).varint(0).string("example:equip").boolean(false)
            .boolean(false).boolean(false).boolean(true).varint(0).string("test:wearers")
            .boolean(true).boolean(true).boolean(true).boolean(false).boolean(false).varint(1298).take();
        Slots slots{};
        slots[36] = {items::stone, 1, 0, ComponentPatch::make(772, {{28, body}}, {}, {})};
        h.setup(slots);
        h.use(false);
        h.tick();
        const auto actor = h.selected(h.replies);
        const auto witness = h.selected(h.observer, h.offset, h.replies);
        if (!member) {
            require(actor == std::vector<Bytes>{h.wire.block_changed_ack(1)} && witness.empty() &&
                    h.engine->player(player)->slots == slots, "the group excludes this player");
            continue;
        }
        std::swap(slots[5], slots[36]);
        auto expected = h.wire.play_named_sound("example:equip", 7, spawn, 1, 1, 0);
        expected.resize(expected.size() - 8);
        require(actor.size() == 3 && witness == std::vector<Bytes>{actor.front()} &&
                actor.front().size() == expected.size() + 8 &&
                std::ranges::equal(expected, std::span{actor.front()}.first(expected.size())),
                "both recipients hear the inline sound supplied by the stack");
        h.menu(actor[1], slots);
        require(h.engine->player(player)->slots == slots, "only a confirmed use changes the head slot");
    }
}

void arm(Dressing& h, std::span<const ItemStack> items) {
    h.network.receive(h.observer, h.play("move_player_pos_rot").f64(4.5).f64(0).f64(.5).f32(90).f32(0).u8(1).take());
    constexpr std::array face{Direction::west, Direction::north, Direction::east};
    std::vector<CommandBody> setup, power;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto device = BlockPos{}.relative(face.at(i));
        setup.push_back(place(device, blocks::dispenser(opposite(face.at(i)))));
        setup.push_back(InsertItem{device, 0, items[i]});
        power.push_back(place(device.relative(face.at(i)), blocks::redstone_block()));
    }
    h.tick(std::move(setup));
    h.tick(std::move(power));
    h.tick();
    h.tick();
    h.selected({});
    h.selected(h.observer, h.offset, {});
    h.tick();
}

CIRCUIT_TEST("dispenser equipment sends each sound before its click without replaying the final outfit") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dressing h(version, false);
        const std::array gear{ItemStack{items::diamond_boots, 1}, ItemStack{items::golden_chestplate, 1},
                              ItemStack{items::iron_helmet, 1}};
        arm(h, gear);
        const std::vector effects{h.packet("sound"), h.packet("level_event")};
        const auto wearer = h.selected(effects);
        auto all = effects;
        all.push_back(h.packet("set_equipment"));
        auto observer = h.selected(h.observer, h.offset, all);
        const std::array<std::pair<std::uint8_t, server::WireStack>, 3> updates{{
            {2, h.convert(gear[0])}, {4, h.convert(gear[1])}, {5, h.convert(gear[2])}}};
        require(std::erase(observer, h.wire.set_equipment(h.sessions.find(h.id)->number, updates)) == 1,
                "one observer outfit with all three distinct pieces");
        require(wearer.size() == 9 && wearer == observer, "wearer and nearby viewer share three sounds and level events");
        std::size_t at = 0;
        for (const auto& e : h.engine->trace()) {
            if (e.kind == TraceKind::dispensed_equipment) {
                const auto* worn = h.engine->dispensed_equipment(e.key);
                require(worn && worn->feet == spawn && e.a == player.hi && e.b == player.lo, "fitted player and sound source");
                h.heard(wearer.at(at++), worn->item);
            } else if (e.kind == TraceKind::level_event) {
                require(wearer.at(at++) == h.wire.level_event(e.a, {e.pos.x, e.pos.y, e.pos.z}, e.b), "click and smoke order");
            }
        }
        require(at == wearer.size(), "no unordered sound");
        h.tick();
        require(h.selected(effects).empty() && h.selected(h.observer, h.offset, all).empty(), "idle frame");
    }
}

CIRCUIT_TEST("dispenser equipment routes custom and shield sounds from player feet to their own audiences") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dressing h(version, false);
        const auto custom = server::item_argument(
            R"(stone[equippable={slot:mainhand,swappable:false,equip_sound:{sound_id:"x:wear",range:4f}}])",
            *protocol::ContentTables::for_protocol(h.bundle.protocol), h.wire.components(), {}).value().stack;
        const std::array gear{custom, ItemStack{items::shield, 1}};
        arm(h, gear);
        const auto who = h.engine->player(player).value();
        require(who.slots[hotbar_first] == custom && who.slots[offhand_slot] == gear[1], "both hands");
        auto wearer = h.selected({h.packet("sound")});
        const auto observer = h.selected(h.observer, h.offset, {h.packet("sound")});
        require(observer.size() == 1 && wearer.size() == 2 && std::erase(wearer, observer.front()) == 1,
                "fixed range is exclusive and the ordinary shield sound reaches both listeners exactly once");
        h.heard(wearer.front(), custom);
        const auto generic = h.wire.player_sound(server::Wire::PlayerSound::equip_generic, spawn, 1, 1, 0);
        require(observer.front().size() == generic.size() &&
                std::equal(generic.begin(), generic.end() - 8, observer.front().begin()), "generic shield sample");
    }
}

ItemStack custom_piece(const Dressing& h, std::string_view text, std::uint8_t count = 1) {
    auto piece = server::item_argument(text, *protocol::ContentTables::for_protocol(h.bundle.protocol),
                                       h.wire.components(), {}).value().stack;
    piece.count = count;
    return piece;
}

CIRCUIT_TEST("dispenser equipment honors a mob holder and tag and broadcasts hostile sounds to both players") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) return;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Dressing h(version, false, data);
        SpawnZombie mob{.position=spawn, .no_ai=true, .no_gravity=true, .can_pick_up_loot=true};
        h.tick({SetDifficulty{2}, SetDayTime{18000}, mob});
        const std::array pieces{
            custom_piece(h, R"(paper[equippable={slot:head,allowed_entities:"minecraft:zombie"}])"),
            custom_piece(h, R"(stone[equippable={slot:chest,allowed_entities:"#minecraft:undead"}])")};
        arm(h, pieces);
        const auto state = h.engine->dump();
        const auto& profile = state.overworld().entities.at(0).undead().loadout.get();
        require(profile.equipment[5] == pieces[0] && profile.equipment[4] == pieces[1] &&
                h.engine->player(player)->slots[5].empty() && h.engine->player(player)->slots[6].empty(),
                "earlier player does not match the holder list or entity tag");
        const std::vector types{h.packet("sound"), h.packet("level_event"), h.packet("set_equipment")};
        const auto check = [&](std::vector<Bytes> frames) {
            const auto packet = std::ranges::find_if(frames, [&](const auto& frame) {
                return protocol::open_packet(frame).value().id == h.packet("set_equipment");
            });
            require(packet != frames.end(), "mob equipment packet");
            const auto number = protocol::open_packet(*packet).value().fields.varint().value();
            const std::array<std::pair<std::uint8_t, server::WireStack>, 2> updates{{
                {4, h.convert(pieces[1])}, {5, h.convert(pieces[0])}}};
            require(number > 0 && *packet == h.wire.set_equipment(number, updates), "both mob slots");
            frames.erase(packet);
            std::size_t next{};
            for (const auto& e : h.engine->trace()) {
                if (e.kind == TraceKind::dispensed_equipment) {
                    const auto& sample = *h.engine->dispensed_equipment(e.key);
                    auto expected = h.wire.equipment_sound(sample.item, spawn, 0, server::Wire::SoundCategory::hostile);
                    auto frame = frames.at(next++);
                    require(frame.size() == expected.size() && frame.size() > 8, "sound holder and random seed");
                    frame.resize(frame.size() - 8);
                    expected.resize(expected.size() - 8);
                    require(frame == expected, "hostile sound at exact feet");
                } else if (e.kind == TraceKind::level_event) {
                    require(frames.at(next++) == h.wire.level_event(e.a, {e.pos.x, e.pos.y, e.pos.z}, e.b),
                            "click and smoke after the sound");
                }
            }
            require(next == 6 && frames.size() == next, "exactly one sound for each assignment");
        };
        check(h.selected(types));
        check(h.selected(h.observer, h.offset, types));
        h.tick();
        require(h.selected(types).empty() && h.selected(h.observer, h.offset, types).empty(), "no repetition");
    }
}

CIRCUIT_TEST("dispenser equipment cannot write into an open crafting window through body or saddle") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
    Dressing h("java-1.21.8", false, data);
    h.tick({place({1, 0, 2}, registry_block("crafting_table"))});
    h.selected({});
    h.input(h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(.5f).f32(1).f32(.5f)
                .boolean(false).boolean(false).varint(1).take());
    h.tick();
    require(h.selected({h.packet("open_screen")}).size() == 1, "crafting window already open");
    const auto before = h.engine->player(player).value();
    const std::array gear{custom_piece(h, "stone[equippable={slot:body}]"),
                          custom_piece(h, "paper[equippable={slot:saddle}]")};
    arm(h, gear);
    const auto after = h.engine->player(player).value();
    require(after.extra_equipment == gear && after.slots == before.slots && after.table == before.table,
            "only the two extra slots changed");
    const auto actor = h.selected({h.packet("sound"), h.packet("container_set_slot"),
                                   h.packet("container_set_content"), h.packet("container_close")});
    auto watching = h.selected(h.observer, h.offset, {h.packet("sound"), h.packet("set_equipment")});
    const std::array<std::pair<std::uint8_t, server::WireStack>, 2> updates{{
        {6, h.convert(gear[0])}, {7, h.convert(gear[1])}}};
    require(std::erase(watching, h.wire.set_equipment(h.sessions.find(h.id)->number, updates)) == 1 &&
            actor.size() == 2 && watching == actor, "two sounds, one outfit and no personal or crafting revisions");
    h.heard(actor.at(0), gear[0]);
    h.heard(actor.at(1), gear[1]);
}

CIRCUIT_TEST("equipment use exchanges body and saddle without inventing personal menu cells") {
    for (bool creative : {false, true}) for (bool occupied : {false, true}) for (bool many : {false, true}) {
        Dressing h("java-1.21.8", creative);
        const auto part = many ? "body" : "saddle";
        const auto index = many ? 0 : 1;
        const auto target = static_cast<std::uint8_t>(extra_equipment_first + index);
        auto paper = custom_piece(h, std::string("paper[equippable={slot:") + part + "}]", many ? 2 : 1);
        auto diamond = custom_piece(h, std::string("diamond[equippable={slot:") + part + "}]", 2);
        Slots slots{};
        slots[hotbar_first] = paper;
        h.setup(slots);
        if (occupied) h.tick({SetPlayerSlot{player, target, diamond, true}});
        h.selected({});
        h.selected(h.observer, h.offset, {});
        h.use(false);
        h.tick();
        const auto equipped = h.engine->player(player).value();
        paper.count = 1;
        if (many) {
            if (!creative) --slots[hotbar_first].count;
            if (occupied) slots[hotbar_first + 1] = diamond;
        } else if (occupied) slots[hotbar_first] = diamond;
        else if (!creative) slots[hotbar_first] = {};
        require(equipped.extra_equipment[index] == paper && equipped.extra_equipment[1 - index].empty() &&
                equipped.slots == slots, "single copy or exchange with a displaced stack");
        const auto actor = h.selected(h.replies);
        const auto other = h.selected(h.observer, h.offset, h.replies);
        const bool full = !creative || (!many && occupied);
        require(actor.size() == (full || occupied ? 3U : 2U) && other.size() == 1 &&
                actor.front() == other.front() && actor.back() == h.wire.block_changed_ack(1), "one sound before acknowledgement");
        h.heard(actor.front(), paper);
        if (full) h.menu(actor.at(1), slots);
        else if (occupied) h.menu(actor.at(1), slots, hotbar_first + 1);
    }
}

CIRCUIT_TEST("equipment use rejects legacy slot writes and leaves older use records unchanged") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dressing h(version, false);
        const auto body = custom_piece(h, "paper[equippable={slot:body}]");
        Slots slots{};
        slots[hotbar_first] = body;
        h.setup(slots);
        h.tick({SetPlayerSlot{player, extra_equipment_first, body},
                PlayerUseItem{player, hotbar_first, spawn, 0, 0, 4.5, true, {}, true}});
        const auto after = h.engine->player(player).value();
        require(after.slots == slots && !after.has_extra_equipment() &&
                std::ranges::any_of(h.engine->trace(), [](const auto& e) { return e.kind == TraceKind::command_rejected; }),
                "an ordinary slot number cannot address the extra space");
        if (h.bundle.protocol == 769) {
            h.use(false);
            h.tick();
            require(h.engine->player(player)->slots == slots && !h.engine->player(player)->has_extra_equipment(),
                    "older right click cannot admit the newer exchange");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

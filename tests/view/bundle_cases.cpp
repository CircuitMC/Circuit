// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/bundle_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/check.hpp"
#include "../../src/server/wire.hpp"

namespace circuit::test {
namespace {
using protocol::Writer;
using contracts::BundleUse;

CIRCUIT_TEST("bundle selection and sound packets use the recorded slot, holder and player coordinates") {
    for (auto version : {769, 772}) {
        const server::Wire wire(version);
        const auto packet = wire.serverbound(protocol::State::play, "bundle_item_selected");
        require(packet == 2, "both protocols");
        const auto read = [&](const protocol::Bytes& bytes) {
            protocol::Reader r(bytes);
            auto parsed = wire.parse_play(packet, r);
            // Sessions refuse what is left of a packet.
            if (parsed && r.remaining()) parsed = std::unexpected(protocol::CodecError::malformed);
            return parsed;
        };
        for (auto index : {-1, 0, 3, 255}) {
            const auto packet = read(Writer{}.varint(36).varint(index).take()).value().value();
            const auto& selected = std::get<server::intent::BundleSelection>(packet);
            require(selected.slot == 36 && selected.index == index, "two signed VarInts");
        }
        for (const auto& malformed : {Writer{}.varint(36).take(), Writer{}.varint(36).varint(0).u8(0).take()})
            require(!read(malformed), "a packet of another length");
        // As recorded (join/inputs): a slot that is none is passed over, and
        // only the later release cannot read an index below -1.
        for (const auto& nowhere : {Writer{}.varint(-1).varint(1).take(), Writer{}.varint(90).varint(-1).take(),
                                    Writer{}.varint(36).varint(256).take()})
            require(!read(nowhere).value(), "selection cannot escape the menu or the dense component");
        const auto below = read(Writer{}.varint(36).varint(-2).take());
        require(wire.protocol() == 772 ? !below : !below.value(), "an index below -1");
        const auto sound = wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "sound");
        for (auto [operation, holder] : {std::pair{BundleUse::insert, 225}, {BundleUse::failed, 226},
                                        {BundleUse::extract, 227}, {BundleUse::drop, 224}}) {
            const bool failed = operation == BundleUse::failed;
            auto expected = Writer{}.varint(sound).varint(holder).varint(7).i32(4).i32(-480).i32(4)
                .f32(failed ? 1.f : .8f).f32(failed ? 1.f : .9f).i64(81).take();
            require(wire.bundle_sound(operation, {.5, -60, .5}, .9f, 81) == expected, "feet and player category");
        }
    }
}
} // namespace
} // namespace circuit::test

namespace circuit::test::avatar {
namespace {
using bundle_fixture::Bags;
using protocol::Writer;

struct Satchel : Host {
    net::ConnId other;
    std::size_t offset{};
    int sequence{};
    std::vector<DropItem> drops;
    std::vector<ContainerClick> clicks;

    static std::shared_ptr<server::ServerData> resources(const Bags& fixture) {
        auto data = std::make_shared<server::ServerData>();
        data->registries = *server::synced_registries(fixture.bundle.protocol);
        data->game = fixture.data;
        return data;
    }
    Satchel(const char* version, const Bags& fixture, std::uint8_t mode = 0)
        : Host(version, portal_rules, nullptr, mode, false, resources(fixture), false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        other = peer->id();
        network.admit({peer, {protocol::Uuid{5, 2}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(other, play("accept_teleportation").varint(1).take());
        tick();
    }
    void equip(ItemStack hand, ItemStack next = {}, ItemStack off = {}) {
        tick({SetPlayerSlot{player, 36, hand}, SetPlayerSlot{player, 37, next}, SetPlayerSlot{player, offhand_slot, off}});
        discard();
    }
    void discard() {
        selected({});
        selected(other, offset, {});
    }
    void select(int index, int slot = 36) {
        input(play("bundle_item_selected").varint(slot).varint(index).take());
    }
    void click(int slot, int button, int mode = 0) {
        input(play("container_click").varint(0).varint(0).i16(slot).i8(button).varint(mode).varint(0).u8(0).take());
    }
    void use(int hand = 0) { input(play("use_item").varint(hand).varint(++sequence).f32(0).f32(0).take()); }
    void release() { input(play("player_action").varint(5).position({}).i8(0).varint(0).take()); }
    PlayerInventory advance(bool repeat = false) {
        sessions.process(network, out, *engine);
        sessions.prepare_tick(*engine);
        if (repeat) sessions.prepare_tick(*engine);
        const auto batch = queue.drain();
        for (const auto& entry : batch) {
            if (const auto* drop = contracts::get_if<DropItem>(&entry.body)) drops.push_back(*drop);
            if (const auto* click = contracts::get_if<ContainerClick>(&entry.body)) clicks.push_back(*click);
        }
        engine->advance(batch);
        sessions.publish(*engine, out);
        out.flush();
        return engine->player(player).value();
    }
    Bytes arm(std::uint8_t flags) const {
        server::Wire::PlayerData data{};
        data.living = flags;
        return wire.player_data(sessions.find(id)->number, data);
    }
    std::vector<int> feedback(net::ConnId who, std::size_t& read) {
        std::vector<int> events;
        for (const auto& frame : selected(who, read, {packet("sound"), packet("add_entity")})) {
            auto opened = protocol::open_packet(frame).value();
            if (opened.id == packet("add_entity")) events.push_back(0);
            else events.push_back(opened.fields.varint().value());
        }
        return events;
    }
};

CIRCUIT_TEST("bundle selection follows a hotbar swap or shift and toggles on repeated selection") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int mode : {0, 1, 2}) {
        Bags fixture(version);
        Satchel h(version, fixture);
        const ItemStack dirt{items::dirt, 4}, eggs{items::egg, 2};
        const auto bag = fixture.bag({dirt, eggs});
        const auto rest = fixture.bag({mode ? dirt : eggs});
        h.equip(bag);
        h.select(1);
        if (!mode) h.select(1);
        else h.click(36, mode == 1 ? 0 : 1, mode);
        h.advance();
        h.discard();
        const auto target = mode == 1 ? 9 : mode == 2 ? 37 : 36;
        h.click(target, 1);
        const auto inv = h.advance();
        require(h.clicks.back().bundle_index == (mode ? 1 : -1) && inv.slots[target] == rest &&
                inv.cursor == (mode ? eggs : dirt), "the selected entry follows this exact bag");
        require(h.feedback(h.id, h.read).empty() && h.feedback(h.other, h.offset) == std::vector{227},
                "only the observer receives the removal cue");
    }
}

CIRCUIT_TEST("bundle selection keeps its position on insertion and cannot outlive a replaced stack") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Bags fixture(version);
        Satchel h(version, fixture);
        const ItemStack stone{items::stone, 2}, dirt{items::dirt, 4}, eggs{items::egg, 2};
        const auto bag = fixture.bag({dirt, eggs});
        const auto packed = fixture.bag({stone, dirt, eggs});
        const auto rest = fixture.bag({stone, eggs});
        h.equip(bag, stone);
        h.select(1);
        h.click(37, 0);
        h.click(36, 0);
        auto inv = h.advance();
        require(inv.cursor.empty() && inv.slots[36] == packed && h.feedback(h.id, h.read).empty() &&
                h.feedback(h.other, h.offset) == std::vector{225}, "insertion updates both inventories");
        h.click(36, 1);
        inv = h.advance();
        require(h.clicks.back().bundle_index == 1 && inv.cursor == dirt && inv.slots[36] == rest,
                "the index still refers to the second position");
        h.click(38, 0);
        h.advance();
        h.select(1);
        h.advance();
        h.equip(bag);
        fixture.bag({eggs});
        h.click(36, 1);
        require(h.advance().cursor == dirt && h.clicks.back().bundle_index == -1, "a replacement starts unselected");
    }
}

CIRCUIT_TEST("bundle hand drops once on turns one, thirteen and fifteen and preserves the empty bag") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int hand : {0, 1}) {
        Bags fixture(version);
        Satchel h(version, fixture, hand);
        const ItemStack dirt{items::dirt, 4}, stone{items::stone, 3}, eggs{items::egg, 2};
        const auto bag = fixture.bag({dirt, eggs, stone});
        const auto rest = fixture.bag({dirt, stone});
        const auto last = fixture.bag({stone});
        const int slot = hand ? offhand_slot : hotbar_first;
        if (hand) h.equip({}, {}, bag);
        else h.equip(bag);
        h.select(1, slot);
        h.use(hand);
        h.use(hand);
        auto inv = h.advance(true);
        require(h.drops.size() == 1 && h.drops.front().bundle_index == 1 && h.drops.front().slot == slot &&
                inv.slots[slot] == rest, "one command on repeated use and repeated preparation");
        const auto saved = h.engine->dump();
        const auto& entries = saved.level(level).entities;
        require(entries.size() == 1 && entries.front().item().stack == eggs &&
                entries.front().item().age + entries.front().item().pickup_delay == 40, "the selected whole stack");
        require(h.feedback(h.id, h.read) == std::vector{0, 224} &&
                h.feedback(h.other, h.offset) == std::vector{227, 0, 224}, "the two cues surround entity appearance");
        for (int turn = 2; turn <= 16; ++turn) {
            inv = h.advance();
            require(h.drops.size() == (turn < 13 ? 1u : turn < 15 ? 2u : 3u) &&
                    inv.slots[slot] == (turn < 13 ? rest : turn < 15 ? last : ItemStack{items::bundle, 1}),
                    "no duplicate or early pulses");
        }
        require(h.drops[1].bundle_index == 0 && h.drops[2].bundle_index == 0, "selection is consumed once");
        h.release();
        h.advance();
        require(h.drops.size() == 3, "manual release");
    }
}

CIRCUIT_TEST("bundle hand cancellation and cooldown share the player clock without instrument sounds") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Bags fixture(version);
        Satchel h(version, fixture);
        const auto full = fixture.bag({{items::dirt, 2}});
        h.equip(full);
        h.use();
        h.release();
        require(h.advance().slots[36] == full && h.drops.empty(), "cancel before the player turn");
        require(h.selected({h.packet("set_entity_data"), h.packet("cooldown")}) == std::vector<Bytes>{h.arm(0)},
                "two flag changes publish the released hand");
        const auto type = h.wire.components().type_id("use_cooldown").value();
        const auto field = Writer{}.f32(1).boolean(true).string("test:satchel").take();
        const auto timer = ComponentPatch::make(h.bundle.protocol, {{type, field}}, {}, {});
        h.equip({items::bundle, 1, 0, timer});
        h.use();
        for (int turn = 1; turn < 200; ++turn) h.advance();
        const std::vector types{h.packet("sound"), h.packet("cooldown"), h.packet("entity_event")};
        require(h.selected(types).empty() && h.drops.empty(), "no completion through turn 199");
        h.advance();
        require(h.selected(types) == std::vector<Bytes>{h.wire.entity_event(h.sessions.find(h.id)->number, 9),
                                                 h.wire.cooldown("test:satchel", 20)},
                "turn 200 completes an empty bag");
    }
}
CIRCUIT_TEST("bundle frozen use publishes once per player pulse, replays no drop on resume and rejects forged receipts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Bags fixture(version);
        Satchel h(version, fixture);
        const ItemStack stone{items::stone, 3}, dirt{items::dirt, 2};
        const auto full = fixture.bag({stone, dirt});
        const auto rest = fixture.bag({stone});
        h.equip(full);
        const auto initial = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = fixture.data;
        auto closed = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.select(1);
        h.use();
        std::vector<TraceRecord> prefix;
        std::vector<protocol::Uuid> dropped;
        for (int pulse = 1; pulse <= 14; ++pulse) {
            const bool due = pulse == 1 || pulse == 13;
            h.sessions.process(h.network, h.out, *closed);
            h.sessions.process(h.network, h.out, *closed);
            const auto inputs = h.queue.drain();
            if (due) {
                require(inputs.size() == 1 && contracts::holds_alternative<DropItem>(inputs.front().body), "a single held drop");
                const auto group = h.engine->apply_command_prefix(inputs);
                require(group.bundle_drops.size() == 1 && group.slots.size() == 1 &&
                        group.slots[0].value == (pulse == 1 ? rest : ItemStack{items::bundle, 1}),
                        "the admitted prefix owns the new stack");
                const auto& body = group.bundle_drops.front();
                dropped.push_back({body.uuid.high, body.uuid.low});
                const auto refuse = [&](auto edit) {
                    auto invalid = group;
                    edit(invalid);
                    bool rejected = false;
                    try { h.sessions.commit_prefix(inputs, invalid); }
                    catch (const std::logic_error&) { rejected = true; }
                    require(rejected, "a partial or unrelated birth cannot publish a debit");
                };
                refuse([](auto& record) { record.bundle_drops.clear(); });
                refuse([](auto& record) { record.bundle_drops[0].position.x += 1; });
                refuse([](auto& record) { record.events[2].a++; });
                refuse([](auto& record) { record.events[1].b++; });
                refuse([](auto& record) { record.events.pop_back(); });
                h.sessions.commit_prefix(inputs, group);
                prefix.insert(prefix.end(), group.events.begin(), group.events.end());
            } else require(inputs.empty(), "idle turns do not advance simulation");
            h.sessions.publish(*closed, h.out);
            h.out.flush();
            require(h.engine->time() == closed->time(), "only the player clock ran");
            require(h.feedback(h.id, h.read) == (due ? std::vector{0, 224} : std::vector<int>{}) &&
                    h.feedback(h.other, h.offset) == (due ? std::vector{227, 0, 224} : std::vector<int>{}),
                    "all viewers receive the live item exactly once");
        }
        require(dropped.size() == 2 && dropped[0] != dropped[1], "independent item identities");
        const auto old = h.id;
        h.network.leave(old);
        h.join();
        h.read = 0;
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        const auto frames = h.selected({h.packet("container_set_content"), h.packet("sound"), h.packet("add_entity")});
        auto slots = std::vector<server::WireStack>(player_slots);
        slots[36] = {h.item(items::bundle), 1};
        require(std::ranges::count(frames, h.wire.container_content(0, 1, slots, {})) == 1, "the current bag on reconnect");
        std::vector<protocol::Uuid> seen;
        for (const auto& frame : frames) {
            auto event = protocol::open_packet(frame).value();
            require(event.id != h.packet("sound"), "no replay of previous cues");
            if (event.id != h.packet("add_entity")) continue;
            event.fields.varint().value();
            const auto uuid = event.fields.uuid().value();
            if (std::ranges::find(dropped, uuid) != dropped.end()) seen.push_back(uuid);
        }
        require(seen == dropped, "the reconnect sees both original identities");
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        std::vector<TraceRecord> delivered;
        h.sessions.publish(*h.engine, h.out, [&](const auto& event) { delivered.push_back(event); });
        h.out.flush();
        require(delivered == h.engine->events() && delivered.size() >= prefix.size() &&
                std::ranges::equal(prefix, std::span{delivered}.first(prefix.size())), "visible trace closes once");
        require(h.feedback(h.id, h.read).empty() && h.engine->player(player)->slots[36] == ItemStack{items::bundle, 1},
                "no repeated birth, sound or charge on the next simulation tick");
    }
}
} // namespace
} // namespace circuit::test::avatar

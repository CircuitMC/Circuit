// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"

namespace circuit::test {
namespace {
CIRCUIT_TEST("crossbow loading, shooting, impact and piercing use the observed wire fields") {
    using Cue = server::Wire::CrossbowSound;
    using protocol::Writer;
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol, {});
        const int sound = wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "sound");
        for (const auto& [cue, holder] : {std::pair{Cue::start, 402}, {Cue::middle, 401}, {Cue::quick1, 403},
                                         {Cue::quick2, 404}, {Cue::quick3, 405}, {Cue::loaded, 400},
                                         {Cue::shoot, 406}, {Cue::hit, 399}}) {
            const auto volume = holder >= 401 && holder <= 405 ? .5f : 1.f;
            const auto expected = Writer{}.varint(sound).varint(holder + (protocol == 769 ? 0 : 2))
                .varint(cue == Cue::hit ? 6 : 7).i32(4).i32(-480).i32(4).f32(volume).f32(.9375f).i64(71).take();
            require(wire.crossbow_sound(cue, 4, -480, 4, .9375f, 71) == expected, "one-based sound holder");
        }
        const auto meta = protocol == 769 ? 0x5d : 0x5c;
        const auto shot = Writer{}.varint(meta).varint(8).u8(8).varint(0).u8(1).u8(9).varint(0).u8(3).u8(255).take();
        require(wire.arrow_metadata(8, {.critical = true, .pierce = 3}) == shot, "critical then piercing");
        const auto hit = Writer{}.varint(meta).varint(8).u8(8).varint(0).u8(0).u8(9).varint(0).u8(0)
            .u8(10).varint(8).boolean(true).u8(255).take();
        require(wire.arrow_metadata(8, {.critical = false, .pierce = 0, .in_ground = true}) == hit,
                "both fields clear on landing");
    }
}
} // namespace
} // namespace circuit::test

namespace circuit::test::avatar {
namespace {
std::shared_ptr<server::ServerData> crossbow_data(const char* version) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return {};
    return std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
}

struct Range : Host {
    std::shared_ptr<const server::ServerData> resources;
    net::ConnId observer;
    std::size_t offset{};
    int sequence{};
    std::vector<PlayerCrossbow> actions;

    Range(const char* version, std::shared_ptr<const server::ServerData> data, std::uint8_t mode = 0,
          bool commands = false)
        : Host(version, portal_rules, nullptr, mode, commands, data, false, 2, false, engine_under_test()),
          resources(std::move(data)) {
        join();
        const auto peer = network.connect(bundle.protocol);
        observer = peer->id();
        network.admit({peer, {protocol::Uuid{5, 2}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(observer, play("accept_teleportation").varint(1).take());
        tick();
    }
    ItemStack weapon(std::string_view text) const {
        const auto ctx = server::component_context(bundle, resources->registries);
        const auto result = server::item_argument(text, *protocol::ContentTables::for_protocol(bundle.protocol),
                                                  wire.components(), ctx);
        require(result && result->consumed == text.size(), text);
        return result->stack;
    }
    void equip(ItemStack main, ItemStack off = {}) {
        tick({SetPlayerSlot{player, 36, main}, SetPlayerSlot{player, 45, off}});
        clear();
    }
    void clear() {
        selected({});
        selected(observer, offset, {});
    }
    void pull(int hand = 0) { input(play("use_item").varint(hand).varint(++sequence).f32(0).f32(0).take()); }
    void release() { input(play("player_action").varint(5).position({}).i8(0).varint(0).take()); }
    PlayerInventory step(bool repeat = false) {
        sessions.process(network, out, *engine);
        sessions.prepare_tick(*engine);
        if (repeat) sessions.prepare_tick(*engine);
        const auto batch = queue.drain();
        for (const auto& entry : batch)
            if (auto* action = contracts::get_if<PlayerCrossbow>(&entry.body)) actions.push_back(*action);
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
    int holder(int legacy) const { return legacy + (bundle.protocol == 769 ? 0 : 2); }
    std::vector<int> cues(bool peer = false) {
        std::vector<int> sounds;
        for (const auto& frame : selected(peer ? observer : id, peer ? offset : read, {packet("sound")}))
            sounds.push_back(protocol::open_packet(frame)->fields.varint().value());
        return sounds;
    }
    std::vector<ItemStack> rounds(const ItemStack& held) const {
        return resources->game->charged_projectiles_of(held.components).value();
    }
    void shot(bool peer, int count, std::uint8_t pierce = 0) {
        const auto audio = packet("sound"), spawn = packet("add_entity");
        const auto inventory = packet("container_set_content"), metadata = packet("set_entity_data");
        const auto frames = selected(peer ? observer : id, peer ? offset : read, {audio, spawn, inventory, metadata});
        std::size_t next{};
        const auto take = [&](int expected) -> const Bytes& {
            require(next < frames.size() && protocol::open_packet(frames[next])->id == expected, "ordered shot frames");
            return frames[next++];
        };
        std::vector<Bytes> repeated;
        for (int i = 0; i < count; ++i) {
            require(protocol::open_packet(take(audio))->fields.varint().value() == holder(406), "firing cue");
            const auto who = protocol::open_packet(take(spawn))->fields.varint().value();
            server::Wire::ArrowData info{};
            info.critical = true;
            if (pierce) info.pierce = pierce;
            repeated.push_back(wire.arrow_metadata(who, info));
            require(take(metadata) == repeated.back(), "critical and piercing on entry");
        }
        if (!peer) take(inventory);
        for (const auto& expected : repeated) require(take(metadata) == expected, "tracker repeats arrow state");
        require(next == frames.size(), "one presentation per shot");
    }
};

CIRCUIT_TEST("a crossbow shoots arrows and rockets beyond the build limits") {
    // Observed on both official servers.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = crossbow_data(version);
        if (!data) continue;
        Range h(version, data, 0, true);
        int moves{};
        for (const double y : {318.6, 320., 330., -66.}) for (const bool rocket : {false, true}) {
            h.command(std::format("tp @s 1.5 {} 1.5 0 -20", y));
            h.tick();
            h.confirm(++moves + 1);
            h.tick();
            const auto kind = rocket ? EntityKind::firework_rocket : EntityKind::arrow;
            const auto count = [&] {
                const auto state = h.engine->dump();
                return std::ranges::count(state.overworld().entities, kind, &Entity::kind);
            };
            h.equip(h.weapon("crossbow[!charged_projectiles]"), {rocket ? items::firework_rocket : items::arrow, 1});
            const auto before = count();
            h.pull();
            for (int i = 0; i <= 27; ++i) h.step();
            h.release();
            h.step();
            h.pull();
            h.step();
            require(count() == before + 1 && std::ranges::count(h.engine->events(), TraceKind::command_rejected, &TraceRecord::kind) == 0,
                    std::format("{} at {} on {}", rocket ? "rocket" : "arrow", y, version));
            // The newest shot left from the height the player stands at.
            const auto state = h.engine->dump();
            const auto& all = state.overworld().entities;
            const auto shot = std::ranges::max_element(all, {}, [&](const Entity& e) { return e.kind == kind ? e.id.value : 0; });
            require(std::abs(shot->position.y - y - 1.5) < 3, std::format("a shot at {} from {}", shot->position.y, y));
        }
    }
}

CIRCUIT_TEST("crossbow loading cues, hand release and discharge reach both clients in order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = crossbow_data(version);
        if (!data) continue;
        Range h(version, data);
        const bool automatic = h.bundle.protocol == 772;
        h.equip(h.weapon("crossbow[!charged_projectiles]"), {items::arrow, 2});
        h.pull();
        for (int elapsed = 0; elapsed <= 25; ++elapsed) {
            h.step(elapsed == 25);
            std::vector<int> expected;
            if (elapsed == 5) expected.push_back(h.holder(402));
            if (elapsed == 13) expected.push_back(h.holder(401));
            if (automatic && elapsed == 25) expected.push_back(h.holder(400));
            if (elapsed == 0) {
                require(h.selected({h.packet("sound"), h.packet("set_entity_data")}) ==
                    std::vector<Bytes>{h.arm(1)}, "first turn only raises the weapon");
            } else require(h.cues() == expected, "loading cue at its elapsed turn");
            require(h.cues(true) == expected, "same timing for the observer");
            require(h.actions.size() == (automatic && elapsed == 25 ? 1u : 0u), "one automatic latch in 772");
        }
        h.release();
        h.release();
        const auto held = h.step();
        const auto finish = automatic ? std::vector<int>{} : std::vector{h.holder(400)};
        require(h.cues() == finish && h.cues(true) == finish, "release loads only on 769");
        require(h.actions.size() == 1 && h.actions[0].ticks == 25 && h.actions[0].slot == 36 &&
                h.rounds(held.slots[36]) == std::vector{ItemStack{items::arrow, 1}} &&
                held.slots[45] == ItemStack{items::arrow, 1}, "one round debited and one stored");
        h.pull();
        h.pull();
        const auto fired = h.step(true);
        require(h.actions.size() == 2 && !h.actions.back().ticks && h.actions.back().slot == 36 &&
                h.rounds(fired.slots[36]).empty() && fired.slots[36].damage == 1 &&
                fired.slots[45] == held.slots[45], "same-turn repeat cannot refire or reload");
        h.shot(false, 1);
        h.shot(true, 1);
    }
}

CIRCUIT_TEST("crossbow offhand quick charge and multishot preserve ammunition and tracker order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = crossbow_data(version);
        if (!data) continue;
        Range h(version, data);
        h.equip({items::arrow, 2}, h.weapon("crossbow[enchantments={quick_charge:3,multishot:1,piercing:2}]"));
        h.pull(1);
        for (int elapsed = 0; elapsed <= 10; ++elapsed) {
            h.step();
            if (elapsed == 0)
                require(h.selected({h.packet("set_entity_data")}) == std::vector<Bytes>{h.arm(3)}, "offhand active");
            std::vector<int> expected;
            if (elapsed == 2) expected.push_back(h.holder(405));
            if (elapsed == 10 && h.bundle.protocol == 772) expected.push_back(h.holder(400));
            require(h.cues(true) == expected, "quick charge has no middle cue");
        }
        h.release();
        const auto loaded = h.step();
        const auto rounds = h.rounds(loaded.slots[45]);
        require(h.actions.size() == 1 && h.actions.front().ticks == 10 && h.actions.front().slot == 45 &&
                loaded.slots[36].count == 1 && rounds.size() == 3 && rounds.front() == loaded.slots[36] &&
                rounds[1] == rounds[2] && data->game->intangible_projectile_of(rounds[1].components),
                "one real arrow and two copies");
        h.clear();
        h.pull(1);
        const auto fired = h.step();
        require(fired.slots[45].damage == 3 && h.rounds(fired.slots[45]).empty(), "one wear per arrow");
        h.shot(false, 3, 2);
        h.shot(true, 3, 2);
    }
}

CIRCUIT_TEST("crossbow short draws, a lost hand and unloaded survival weapons cannot fabricate charges") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = crossbow_data(version);
        if (!data) continue;
        Range h(version, data);
        const ItemStack gun{items::crossbow, 1};
        h.equip(gun);
        h.pull();
        h.step();
        require(h.selected({h.packet("set_entity_data"), h.packet("sound")}).empty(), "no ammunition");
        h.equip(gun, {items::arrow, 1});
        h.pull();
        for (int i = 0; i != 24; ++i) h.step();
        h.release();
        require(h.step().slots[36] == gun && h.actions.empty(), "one turn too early");
        h.pull();
        h.step();
        h.input(h.play("set_carried_item").i16(1).take());
        for (int i = 0; i != 26; ++i) h.step();
        h.release();
        require(h.step().slots[45].count == 1 && h.actions.empty(), "changing the held item cancels use");
        Range creative(version, data, 1);
        creative.equip(creative.weapon("crossbow[enchantments={quick_charge:6}]"));
        creative.pull();
        creative.step();
        creative.step();
        creative.release();
        const auto shots = creative.rounds(creative.step().slots[36]);
        require(creative.actions.size() == 1 && creative.actions[0].ticks == 1 && shots.size() == 1 &&
                data->game->intangible_projectile_of(shots.front().components), "one turn, creative arrow");
        creative.pull();
        require(!creative.step().slots[36].damage && creative.actions.size() == 2, "creative preserves durability");
    }
}

CIRCUIT_TEST("crossbow frozen latches and shots publish once, survive reconnect and close without replay") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = crossbow_data(version);
        if (!data) continue;
        Range h(version, data);
        h.equip(h.weapon("crossbow[enchantments={quick_charge:5,piercing:2}]"), {items::arrow, 2});
        const auto initial = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data->game;
        auto closed = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const bool automatic = h.bundle.protocol == 772;
        std::vector<TraceRecord> records;
        protocol::Uuid shot{};
        for (int pulse = 0; pulse <= 4; ++pulse) {
            if (pulse == 0) h.pull();
            if (pulse == 2) h.release();
            if (pulse == 3) {
                h.pull();
                h.pull();
            }
            h.sessions.process(h.network, h.out, *closed);
            h.sessions.process(h.network, h.out, *closed);
            const auto inputs = h.queue.drain();
            const bool load = pulse == (automatic ? 1 : 2);
            if (load || pulse == 3) {
                require(inputs.size() == 1 && contracts::holds_alternative<PlayerCrossbow>(inputs[0].body) &&
                        contracts::get<PlayerCrossbow>(inputs[0].body).ticks == (load ? 1 : 0),
                        "one irreversible action per hand input");
                const auto group = h.engine->apply_command_prefix(inputs);
                const auto refuse = [&](auto edit) {
                    auto invalid = group;
                    edit(invalid);
                    bool rejected = false;
                    try { h.sessions.commit_prefix(inputs, invalid); }
                    catch (const std::logic_error&) { rejected = true; }
                    require(rejected, "refuse a partial or mismatched receipt before unlocking the next action");
                };
                refuse([](auto& r) { r.events.pop_back(); });
                if (load) {
                    require(group.crossbow_projectiles.empty() && group.slots.size() == 2 &&
                            h.rounds(group.slots.at(0).value) == std::vector{ItemStack{items::arrow, 1}} &&
                            group.slots.at(1).value.count == 1, "the latch consumes one arrow now");
                    refuse([](auto& r) { ++r.events.back().c; });
                    refuse([](auto& r) { ++r.events.back().a; });
                } else {
                    require(group.crossbow_projectiles.size() == 1 && group.slots.size() == 1 &&
                            h.rounds(group.slots.at(0).value).empty() && group.slots[0].value.damage == 1,
                            "shot and empty crossbow belong to the same receipt");
                    const auto& uuid = group.crossbow_projectiles.front().uuid;
                    shot = {uuid.high, uuid.low};
                    refuse([](auto& r) { r.crossbow_projectiles.clear(); });
                    refuse([](auto& r) { ++r.events.at(1).a; });
                    refuse([](auto& r) { ++r.crossbow_projectiles.front().arrow().shot->owner.lo; });
                    refuse([](auto& r) { r.crossbow_projectiles.front().velocity.z += 0.25; });
                }
                h.sessions.commit_prefix(inputs, group);
                records.insert(records.end(), group.events.begin(), group.events.end());
            } else require(inputs.empty(), "idle turn does not advance simulation");
            h.sessions.publish(*closed, h.out);
            h.out.flush();
            if (pulse == 3) {
                h.shot(false, 1, 2);
                h.shot(true, 1, 2);
            } else {
                std::vector<int> expected;
                if (pulse == 1) expected.push_back(h.holder(405));
                if (load) expected.push_back(h.holder(400));
                require(h.cues() == expected && h.cues(true) == expected, "cues use only the player clock");
            }
            require(h.engine->time() == closed->time(), "no physics step while frozen");
        }
        h.network.leave(h.id);
        h.join();
        h.read = 0;
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        const auto births = [&](bool inspect) {
            int count = 0;
            for (const auto& frame : h.selected({h.packet("add_entity"), h.packet("sound")})) {
                auto opened = protocol::open_packet(frame).value();
                require(opened.id != h.packet("sound"), "prior cues stay silent");
                opened.fields.varint().value();
                if (opened.fields.uuid().value() == shot) ++count;
            }
            require(count == (inspect ? 1 : 0), "only a new subscriber sees the original birth");
        };
        births(true);
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        std::vector<TraceRecord> delivered;
        h.sessions.publish(*h.engine, h.out, [&](const auto& event) { delivered.push_back(event); });
        h.out.flush();
        births(false);
        const auto after = h.engine->player(player).value();
        require(after.slots[36].damage == 1 && after.slots[45].count == 1 &&
                delivered == h.engine->events() && delivered.size() >= records.size() &&
                std::ranges::equal(records, std::span{delivered}.first(records.size())),
                "one authoritative charge and shot, complete visible log");
    }
}
} // namespace
} // namespace circuit::test::avatar

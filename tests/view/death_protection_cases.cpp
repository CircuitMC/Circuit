// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/item_consumption.hpp"
#include <circuit/gameplay/food.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
using protocol::Writer;
const ItemStack totem{items::totem_of_undying, 1};

PlayerHurt wound(float amount = 100, Harm cause = Harm::magic) {
    return {player, amount, static_cast<std::uint8_t>(cause)};
}

struct Rescued : Host {
    net::ConnId other;
    std::size_t offset{};

    static std::shared_ptr<server::ServerData> definitions(const char* version) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto data = std::make_shared<server::ServerData>();
        data->registries = *server::synced_registries(bundle.protocol);
        auto game = std::make_shared<GameData>();
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        game->consumption_of = [codec, ctx = server::component_context(bundle, data->registries)](const ItemStack& stack) {
            return server::item_consumption::resolve(*codec, ctx, stack);
        };
        game->death_protection_of = [](const ItemStack& stack) -> std::optional<GameData::DeathProtection> {
            if (stack == totem) return food::totem();
            if (stack.item == items::stick) return GameData::DeathProtection{};
            if (stack.item == items::egg)
                return GameData::DeathProtection{food::Teleport{.2f}, food::Teleport{.2f}};
            if (stack.item != items::dirt) return {};
            const auto sound = [](const char* key) {
                return food::PlaySound{Writer{}.varint(0).string(key).boolean(false).take()};
            };
            return GameData::DeathProtection{sound("test:start"), food::ApplyEffects{{{2, {1, 50}}}},
                                             food::ClearEffects{}, sound("test:end")};
        };
        data->game = std::move(game);
        return data;
    }

    explicit Rescued(const char* version)
        : Host(version, portal_rules, nullptr, 0, false, definitions(version), false, 2, false, engine_under_test()) {
        join();
        auto peer = network.connect(bundle.protocol);
        other = peer->id();
        network.admit({peer, {protocol::Uuid{5, 2}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(other, play("accept_teleportation").varint(1).take());
        tick({SetGameRule{"naturalRegeneration", 0}, SetGameRule{"keepInventory", 1}});
    }
    void equip(ItemStack hand, ItemStack off = {}, bool prior = false) {
        std::vector<CommandBody> commands{SetPlayerSlot{player, 36, hand}, SetPlayerSlot{player, 45, off}};
        if (prior) commands.emplace_back(std::in_place_type<PlayerEffect>, player, 0, 2, 400);
        tick(std::move(commands));
        selected({});
        selected(other, offset, {});
    }
    std::vector<int> types() const {
        return {packet("damage_event"), packet("update_mob_effect"), packet("remove_mob_effect"),
                packet("entity_event"), packet("container_set_slot"), packet("set_health"), packet("player_combat_kill")};
    }
    int number() const { return sessions.find(id)->number; }
    Bytes status(int code) const { return wire.entity_event(number(), code); }
    bool slot(const Bytes& frame, int index) const {
        auto opened = protocol::open_packet(frame).value();
        if (opened.id != packet("container_set_slot") || opened.fields.varint().value() != 0) return false;
        opened.fields.varint().value();
        return opened.fields.i16().value() == index;
    }
    void grants(const std::vector<Bytes>& frames, int first) const {
        require(frames.at(first) == wire.update_mob_effect(number(), 9, 1, 900, 14) &&
                frames.at(first + 1) == wire.update_mob_effect(number(), 21, 1, 100, 14) &&
                frames.at(first + 2) == wire.update_mob_effect(number(), 11, 0, 800, 14) &&
                frames.at(first + 3) == status(35), "three fresh levels before activation");
    }
};

CIRCUIT_TEST("death protection presents damage, cleared effects, the winning hand and the first regeneration pulse") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool off : {false, true}) {
        Rescued h(version);
        h.equip(off ? ItemStack{} : totem, totem, true);
        h.tick({wound()});
        const auto frames = h.selected(h.types());
        require(frames.size() == 8 && protocol::open_packet(frames[0])->id == h.packet("damage_event") &&
                frames[1] == h.wire.remove_mob_effect(h.number(), 0), "damage before clearing speed");
        h.grants(frames, 2);
        require(h.slot(frames[6], off ? 45 : 36) && frames[7] == h.wire.set_health(2, 20, 5),
                "hand changes first and regeneration acts immediately");
        const auto observer = h.selected(h.other, h.offset, h.types());
        require(observer == std::vector<Bytes>{frames[0], h.status(35)}, "the observer sees no private effects or inventory");
        const auto inventory = h.engine->player(player).value();
        require(!inventory.avatar->living.dead && inventory.avatar->living.absorption == 8 &&
                inventory.slots[off ? 45 : 36].empty() && (off || inventory.slots[45] == totem), "one hand consumed");
        h.tick();
        require(h.selected(h.types()).empty(), "the following update cannot repeat a protection");
    }
}

CIRCUIT_TEST("death protection can play twice when only the first wound has fresh damage feedback") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Rescued h(version);
        h.equip(totem, totem);
        h.tick({wound(), wound(), wound(180)});
        const auto frames = h.selected(h.types());
        require(frames.size() == 15 && protocol::open_packet(frames[0])->id == h.packet("damage_event"),
                "one fresh damage and two protected hits");
        h.grants(frames, 1);
        for (auto id : {9, 11, 21})
            require(std::ranges::count(frames, h.wire.remove_mob_effect(h.number(), id)) == 1, "first grant cleared");
        h.grants(frames, 8);
        require(h.slot(frames[12], 36) && h.slot(frames[13], 45) && frames[14] == h.wire.set_health(2, 20, 5),
                "both hands are gone before the first regeneration pulse");
        const auto observer = h.selected(h.other, h.offset, h.types());
        require(observer == std::vector<Bytes>{frames[0], h.status(35), h.status(35)}, "two public activations");
    }
}

CIRCUIT_TEST("death protection handles empty and ordered custom actions without adding the default effects") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool empty : {false, true}) {
        Rescued h(version);
        h.equip({empty ? items::stick : items::dirt, 3}, totem, true);
        h.tick({wound()});
        auto kinds = h.types();
        kinds.push_back(h.packet("sound"));
        const auto cue = [&](const Bytes& frame, std::string_view name) {
            auto packet = protocol::open_packet(frame).value();
            return packet.id == h.packet("sound") && packet.fields.varint().value() == 0 &&
                   packet.fields.string().value() == name;
        };
        auto frames = h.selected(kinds);
        std::erase_if(frames, [&](const Bytes& frame) {
            return protocol::open_packet(frame)->id == h.packet("sound") &&
                   !cue(frame, "test:start") && !cue(frame, "test:end");
        });
        if (!empty) {
            require(frames.size() == 9 && cue(frames[1], "test:start") && cue(frames[5], "test:end"),
                    "the two sounds surround the three effect packets and precede event 35");
            const auto observer = h.selected(h.other, h.offset, kinds);
            std::vector<Bytes> public_steps;
            for (const auto& packet : observer)
                if (packet == h.status(35) || cue(packet, "test:start") || cue(packet, "test:end"))
                    public_steps.push_back(packet);
            require(public_steps == std::vector<Bytes>{frames[1], frames[5], h.status(35)}, "public sounds precede activation");
            frames.erase(frames.begin() + 5);
            frames.erase(frames.begin() + 1);
        }
        require(frames.size() == (empty ? 4u : 7u) && protocol::open_packet(frames.front())->id == h.packet("damage_event"),
                "only declared actions");
        if (!empty) {
            require(frames[1] == h.wire.update_mob_effect(h.number(), 2, 1, 50, 14) &&
                    std::ranges::count(frames, h.wire.remove_mob_effect(h.number(), 2)) == 1 &&
                    std::ranges::count(frames, h.wire.remove_mob_effect(h.number(), 0)) == 1, "grant before clearing");
        }
        const auto tail = frames.size() - 3;
        require(frames[tail] == h.status(35) && h.slot(frames[tail + 1], 36) && frames.back() == h.wire.set_health(1, 20, 5),
                "empty protection still presents the saved hand and one health");
        const auto inventory = h.engine->player(player).value();
        require(inventory.slots[36].count == 2 && inventory.slots[45] == totem &&
                inventory.avatar->living.effects.empty() != empty, "one charge and the intended effects");
    }
}

CIRCUIT_TEST("death protection from the offhand follows a lethal meal and precedes the returned bowl") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Rescued h(version);
        const auto field = [&](const char* name) { return h.wire.components().type_id(name).value(); };
        auto effects = Writer{}.boolean(false).boolean(false).varint(1).varint(6).varint(3).varint(40)
            .boolean(false).boolean(true).boolean(true).boolean(false).boolean(false).take();
        std::vector<ComponentPatch::Added> fields{
            {field("consumable"), Writer{}.f32(.10f).varint(1).varint(1).boolean(false).varint(0).take()},
            {field("use_remainder"), Writer{}.varint(1).varint(h.item(items::bowl)).varint(0).varint(0).take()},
            {field("potion_contents"), std::move(effects)}};
        h.equip({items::stone, 2, 0, ComponentPatch::make(h.bundle.protocol, std::move(fields), {}, {})}, totem);
        h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        h.tick();
        h.tick();
        const auto frames = h.selected(h.types());
        require(frames.size() == 10 && frames.front() == h.status(9) &&
                protocol::open_packet(frames[1])->id == h.packet("damage_event"), "finish use before the wound");
        h.grants(frames, 2);
        require(frames[6] == h.wire.set_health(1, 20, 5) && h.slot(frames[7], 36) && h.slot(frames[8], 37) &&
                h.slot(frames[9], 45), "health then debit, bowl and spent totem");
        h.tick();
        require(h.selected(h.types()) == std::vector<Bytes>{h.wire.set_health(2, 20, 5)}, "next regeneration pulse");
    }
}

CIRCUIT_TEST("death protection never replaces the death screen for a void or kill injury") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto cause : {Harm::void_, Harm::kill}) {
        Rescued h(version);
        h.equip(totem, totem);
        h.tick({wound(1000, cause)});
        const auto frames = h.selected(h.types());
        const auto inv = h.engine->player(player).value();
        require(std::ranges::count(frames, h.status(35)) == 0 && std::ranges::count(frames, h.status(3)) == 1 &&
                inv.avatar->living.dead && inv.slots[36] == totem && inv.slots[45] == totem,
                "death event with both items intact");
    }
}

CIRCUIT_TEST("death protection sends each rejected position and return without a second sound or camera move") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool blocked : {false, true}) {
        Rescued h(version);
        h.equip({items::egg, 1});
        std::vector<CommandBody> commands;
        if (blocked) {
            // The one-layer floor alone leaves no support below a negative
            // sample. Add a second layer so all sixteen trials hit a block.
            commands.push_back(place({0, -2, 0}, blocks::stone()));
            commands.push_back(place({0, 0, 0}, blocks::stone()));
        }
        commands.push_back(wound());
        h.tick(std::move(commands));
        const auto& events = h.engine->events();
        const auto event = std::ranges::find(events, TraceKind::death_protection, &TraceRecord::kind);
        require(event != events.end(), "the egg was consumed");
        const auto* report = h.engine->death_protection(event->key);
        require(report && report->landings.size() == 2 && report->rejected.size() == 2, "two attempted jumps");
        auto at = report->origin;
        int sequence = 1, passed = 0, failed = 0;
        std::vector<Bytes> expected, observed;
        const auto position = [&](Vec3 point) {
            expected.push_back(h.wire.player_position(++sequence, point, 0, 0, 504));
        };
        for (int hop = 0; hop < 2; ++hop) {
            if (blocked) require(report->rejected[hop].size() == 16, "sixteen returns for each blocked jump");
            for (auto trial : report->rejected[hop]) {
                position(trial);
                position(at);
                ++failed;
            }
            if (report->landings[hop]) {
                at = *report->landings[hop];
                position(at);
                expected.push_back(h.status(46));
                observed.push_back(h.status(46));
                ++passed;
            }
        }
        expected.push_back(h.status(35));
        observed.push_back(h.status(35));
        const std::vector types{h.packet("player_position"), h.packet("entity_event")};
        require((blocked ? failed == 32 && !passed : passed == 2) && h.selected(types) == expected,
                "a rejected jump returns to the last accepted destination before the next attempt");
        require(h.selected(h.other, h.offset, types) == observed && h.sessions.find(h.id)->position == at,
                "the observer and camera see only real moves");
    }
}
} // namespace
} // namespace circuit::test::avatar

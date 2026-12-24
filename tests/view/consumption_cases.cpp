// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/item_consumption.hpp"
#include "../../src/server/consumption.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/potions.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::test::avatar {
namespace {
using Wire = server::Wire;
using protocol::Writer;
constexpr auto group = "test:snack";

std::shared_ptr<server::ServerData> meals(const char* version, bool legacy_effects) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    auto data = std::make_shared<server::ServerData>();
    auto game = std::make_shared<GameData>();
    data->registries = *server::synced_registries(bundle.protocol);
    const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
    game->consumption_of = [codec, ctx = server::component_context(bundle, data->registries)](const ItemStack& stack) {
        return server::item_consumption::resolve(*codec, ctx, stack);
    };
    if (legacy_effects) game->item_effects_of = [codec](const ItemStack& stack) {
        return server::consumed_effects(*codec, stack);
    };
    data->game = std::move(game);
    return data;
}

Bytes sip() { return Writer{}.varint(0).string("test:sip").boolean(true).f32(4).take(); }

struct Dining : Host {
    net::ConnId other;
    std::size_t offset{};
    int seq{};
    std::vector<ConsumeItem> attempts;

    explicit Dining(const char* version, int mode = 0, bool legacy_effects = false)
        : Host(version, portal_rules, nullptr, mode, false, meals(version, legacy_effects), false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        other = peer->id();
        network.admit({peer, {protocol::Uuid{5, 2}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(other, play("accept_teleportation").varint(1).take());
        advance();
    }
    void advance(std::vector<CommandBody> extra = {}) {
        sessions.process(network, out, *engine, {}, view::Sessions::Clock::time_point{});
        for (auto& command : extra) queue.admit(std::move(command)).value();
        sessions.prepare_tick(*engine);
        const auto batch = queue.drain();
        for (const auto& command : batch)
            if (const auto* use = contracts::get_if<ConsumeItem>(&command.body)) attempts.push_back(*use);
        engine->advance(batch);
        sessions.publish(*engine, out);
        out.flush();
    }
    void equip(ItemStack hand, ItemStack off = {}) {
        advance({SetPlayerSlot{player, hotbar_first, hand}, SetPlayerSlot{player, offhand_slot, off}});
        selected({});
        selected(other, offset, {});
    }
    void use(int hand = 0) { input(play("use_item").varint(hand).varint(++seq).f32(0).f32(0).take()); }
    void cancel() { input(play("player_action").varint(5).position({0, 0, 0}).i8(0).varint(0).take()); }
    std::uint16_t field(std::string_view key) const { return wire.components().type_id(key).value(); }
    ItemStack snack(float seconds, std::optional<bool> always, bool bowl = false, bool timer = false) const {
        std::vector<ComponentPatch::Added> fields;
        if (always) fields.push_back({field("food"), Writer{}.varint(0).f32(6).boolean(*always).take()});
        auto body = Writer{}.f32(seconds).varint(2).varint(0).string("test:sip").boolean(true).f32(4)
            .boolean(false).varint(0).take();
        fields.push_back({field("consumable"), std::move(body)});
        if (bowl) fields.push_back({field("use_remainder"),
            Writer{}.varint(1).varint(item(items::bowl)).varint(0).varint(0).take()});
        if (timer) fields.push_back({field("use_cooldown"), Writer{}.f32(1.5f).boolean(true).string(group).take()});
        return {items::stone, 2, 0, ComponentPatch::make(bundle.protocol, std::move(fields), {}, {})};
    }
    Bytes arm(std::uint8_t bits) const {
        Wire::PlayerData data{};
        data.living = bits;
        return wire.player_data(sessions.find(id)->number, data);
    }
    static bool match(const Bytes& packet, const Bytes& expected) {
        return packet.size() == expected.size() && packet.size() > 8 &&
            std::ranges::equal(std::span(packet).first(packet.size() - 8), std::span(expected).first(expected.size() - 8));
    }
    Bytes cue(bool food) const {
        return wire.consume_sound(sip(), spawn, food ? 1.f : .5f, 1, 0,
                                  food ? Wire::SoundCategory::neutral : Wire::SoundCategory::player);
    }
};

CIRCUIT_TEST("food component instantaneous uses refresh the inventory without a raised hand") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (float seconds : {0.f, .01f}) {
        Dining h(version);
        const auto stack = h.snack(seconds, true, true);
        h.equip(stack);
        const auto initial = h.engine->player(player)->avatar->saturation;
        h.use();
        h.advance();
        const auto now = h.engine->player(player);
        require(h.attempts.size() == 1 && h.attempts.front().stack == stack && h.attempts.front().resolved &&
                !h.attempts.front().with_components && now->slots[36].count == 1 &&
                now->slots[37] == ItemStack{items::bowl, 1}, "one tag 100 consumption with a returned bowl");
        require(now->avatar->food == 20 && now->avatar->saturation == initial + 6, "zero nutrition allows saturation");
        const auto owner = h.selected({h.packet("entity_event"), h.packet("sound"), h.packet("container_set_content"),
                                       h.packet("container_set_slot"), h.packet("set_entity_data")});
        require(owner.size() == 3 && Dining::match(owner[0], h.cue(true)) &&
                Dining::match(owner[1], h.wire.player_sound(Wire::PlayerSound::burp, spawn, .5f, 1, 0)) &&
                protocol::open_packet(owner[2])->id == h.packet("container_set_content"), "meal, burp and full inventory");
        const auto peer = h.selected(h.other, h.offset, {h.packet("entity_event"), h.packet("sound"), h.packet("set_entity_data")});
        require(peer.size() == 3 && Dining::match(peer.front(), h.cue(false)) &&
                peer[1] == owner[0] && peer[2] == owner[1], "the witness alone also hears the bite");
    }
}

CIRCUIT_TEST("food component delayed offhand meals acknowledge a completed use before the shared cooldown") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dining h(version);
        auto snack = h.snack(.15f, true, true, true);
        auto last = snack;
        last.count = 1;
        h.equip(snack, last);
        h.use(1);
        h.advance();
        require(h.selected({h.packet("set_entity_data")}) == std::vector<Bytes>{h.arm(3)}, "offhand raised");
        h.advance();
        require(h.attempts.empty(), "two of three steps do not consume the stack");
        h.advance();
        const auto result = h.selected({h.packet("entity_event"), h.packet("sound"), h.packet("cooldown")});
        require(result.size() == 4 && result[0] == h.wire.entity_event(h.sessions.find(h.id)->number, 9) &&
                Dining::match(result[1], h.cue(true)) && result.back() == h.wire.cooldown(group, 30),
                "completion precedes food sounds and cooldown");
        require(h.engine->player(player)->slots[offhand_slot] == ItemStack{items::bowl, 1}, "bowl replaces the last item");
        h.use();
        for (int i = 0; i < 3; ++i) h.advance();
        require(h.attempts.size() == 1 && h.attempts.front().slot == offhand_slot &&
                h.engine->player(player)->slots[hotbar_first] == snack, "group cooldown reaches the other hand");
    }
}

CIRCUIT_TEST("food component hunger checks and cancellation distinguish a snack from a plain consumable") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dining h(version);
        const auto plain = h.snack(.10f, std::nullopt);
        h.equip(h.snack(.10f, false), plain);
        h.use();
        h.advance();
        h.advance();
        require(h.attempts.empty() && h.selected({h.packet("set_entity_data")}).empty(),
                "zero nutrition still obeys a full hunger bar");
        h.use(1);
        h.advance();
        h.cancel();
        h.advance();
        require(h.attempts.empty() && h.engine->player(player)->slots[offhand_slot] == plain, "release stops the timer");
        h.equip(plain);
        h.use();
        h.advance();
        h.advance();
        require(h.attempts.size() == 1 && h.engine->player(player)->slots[hotbar_first].count == 1 &&
                h.selected({h.packet("entity_event"), h.packet("sound")}) ==
                    std::vector<Bytes>{h.wire.entity_event(h.sessions.find(h.id)->number, 9)},
                "a plain consumable completes without the two food sounds");
        const auto sounds = h.selected(h.other, h.offset, {h.packet("sound")});
        require(sounds.size() == 1 && Dining::match(sounds.front(), h.cue(false)), "one final sip to the listener");
    }
}

CIRCUIT_TEST("food component removals and changed hand profiles cannot spend an earlier use") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dining h(version);
        auto apple = [&](std::string_view key) {
            return ItemStack{items::apple, 2, 0, ComponentPatch::make(h.bundle.protocol, {}, {h.field(key)}, {})};
        };
        h.equip(apple("consumable"), apple("food"));
        h.use();
        h.advance();
        require(h.selected({h.packet("set_entity_data")}).empty(), "removed consumable suppresses the apple timer");
        h.use(1);
        h.advance();
        require(h.selected({h.packet("set_entity_data")}) == std::vector<Bytes>{h.arm(3)},
                "removing food keeps the consumable available at full hunger");
        h.cancel();
        h.advance();
        h.equip(h.snack(.15f, true));
        const auto replacement = h.snack(.10f, true);
        h.use();
        h.advance();
        h.advance({SetPlayerSlot{player, hotbar_first, replacement}});
        h.advance();
        require(h.attempts.empty() && h.engine->player(player)->slots[hotbar_first] == replacement &&
                h.selected({h.packet("entity_event"), h.packet("sound")}).empty(),
                "replacing only the components cancels the old completion");
    }
}

ItemStack actions(const Dining& h, Writer script, bool timed = false) {
    std::vector<ComponentPatch::Added> fields{{h.field("consumable"), script.take()}};
    if (timed) fields.push_back({h.field("use_cooldown"), Writer{}.f32(1.5f).boolean(true).string(group).take()});
    return {items::stone, 1, 0, ComponentPatch::make(h.bundle.protocol, std::move(fields), {}, {})};
}

Writer script(int count) {
    Writer packet;
    packet.f32(.10f).varint(1).varint(1).boolean(false).varint(count);
    return packet;
}

void play_sound(Writer& body, std::string_view name) {
    body.varint(4).varint(0).string(name).boolean(true).f32(4);
}

Bytes playback(const Dining& h, std::string_view name, Vec3 at) {
    auto holder = Writer{}.varint(0).string(name).boolean(true).f32(4).take();
    const Vec3 center{std::floor(at.x) + .5, std::floor(at.y) + .5, std::floor(at.z) + .5};
    return h.wire.consume_sound(holder, center, 1.f, 1.f, 0, Wire::SoundCategory::player);
}

CIRCUIT_TEST("food component action sounds follow the declared order and precede a shared cooldown") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dining h(version);
        auto body = script(2);
        play_sound(body, "test:first");
        play_sound(body, "test:last");
        h.equip(actions(h, std::move(body), true));
        h.use();
        h.advance();
        h.advance();
        const std::vector kinds{h.packet("sound"), h.packet("cooldown"), h.packet("entity_event")};
        const auto own = h.selected(kinds);
        require(own.size() == 4 && own[0] == h.wire.entity_event(1, 9) && Dining::match(own[1], playback(h, "test:first", spawn)) &&
                Dining::match(own[2], playback(h, "test:last", spawn)) && own[3] == h.wire.cooldown(group, 30),
                "explicit action sounds use the player's block center before the timer");
        const auto peer = h.selected(h.other, h.offset, kinds);
        require(peer.size() == 3 && peer[1] == own[1] && peer[2] == own[2], "only the peer starts with the bite");
    }
}

CIRCUIT_TEST("food component action teleport places a sound on each side of the movement receipt") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dining h(version);
        auto body = script(3);
        play_sound(body, "test:start");
        body.varint(3).f32(3.f);
        play_sound(body, "test:finish");
        h.equip(actions(h, std::move(body), true));
        h.use();
        h.advance();
        h.advance();
        h.advance();
        const auto at = h.engine->player(player)->avatar->position;
        require(at != spawn && std::abs(at.x - spawn.x) <= 1.5 && std::abs(at.z - spawn.z) <= 1.5 && at.y >= 0 && at.y < 1,
                "a supported landing preserves its fractional position");
        const auto frames = h.selected({h.packet("entity_event"), h.packet("player_position"), h.packet("cooldown"), h.packet("sound")});
        require(frames.size() == 7 && frames[0] == h.wire.entity_event(1, 9) &&
                Dining::match(frames[1], playback(h, "test:start", spawn)) &&
                protocol::open_packet(frames[2])->id == h.packet("player_position") && frames[3] == h.wire.entity_event(1, 46) &&
                Dining::match(frames[4], h.wire.player_sound(Wire::PlayerSound::chorus_teleport, at, 1.f, 1.f, 0)) &&
                Dining::match(frames[5], playback(h, "test:finish", at)) && frames[6] == h.wire.cooldown(group, 30),
                "the destination, arrival event and both sounds precede cooldown");
    }
}

CIRCUIT_TEST("food component temporary action effects are visible through the slot change") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dining h(version);
        for (auto duration : {-5, 0, 1}) {
            auto body = script(1);
            body.varint(0).varint(1).varint(0).varint(1).varint(duration)
                .boolean(false).boolean(true).boolean(true).boolean(false).f32(1);
            h.equip(actions(h, std::move(body)));
            h.use();
            h.advance();
            h.advance();
            const auto frames = h.selected({h.packet("update_mob_effect"), h.packet("remove_mob_effect"),
                                            h.packet("container_set_slot")});
            require(frames.size() >= 3 && frames.front() == h.wire.update_mob_effect(1, 0, 1, duration, 14) &&
                    frames.back() == h.wire.remove_mob_effect(1, 0), "short-lived speed is announced and then removed");
        }
        auto body = script(2);
        body.varint(0).varint(1).varint(0).varint(1).varint(80)
            .boolean(false).boolean(true).boolean(true).boolean(false).f32(1).varint(2);
        h.equip(actions(h, std::move(body)));
        h.use();
        h.advance();
        h.advance();
        require(h.selected({h.packet("update_mob_effect"), h.packet("remove_mob_effect")}) ==
                    std::vector<Bytes>{h.wire.update_mob_effect(1, 0, 1, 80, 14), h.wire.remove_mob_effect(1, 0)},
                "a later clear can remove the effect during the same use");
    }
}

CIRCUIT_TEST("food component drink and stew contents precede the declared actions on a plain item") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Dining h(version);
        const auto consume = [&](ComponentPatch::Added field, bool clear) {
            auto packet = script(clear ? 1 : 0);
            if (clear) packet.varint(2);
            std::vector<ComponentPatch::Added> fields{{h.field("consumable"), packet.take()}, std::move(field)};
            h.equip({items::stone, 1, 0, ComponentPatch::make(h.bundle.protocol, std::move(fields), {}, {})});
            const auto before = h.attempts.size();
            h.use();
            h.advance();
            h.advance();
            require(h.attempts.size() == before + 1 && h.attempts.back().resolved, "the component read was admitted");
            return h.selected({h.packet("update_mob_effect"), h.packet("remove_mob_effect")});
        };
        const auto stew = [&](int id, int duration) {
            return ComponentPatch::Added{h.field("suspicious_stew_effects"), Writer{}.varint(1).varint(id).varint(duration).take()};
        };
        require(consume(stew(0, 60), true) ==
                    std::vector<Bytes>{h.wire.update_mob_effect(1, 0, 0, 60, 14), h.wire.remove_mob_effect(1, 0)},
                "speed comes before clear even when the hand holds stone");
        require(consume(stew(0, 0), false) ==
                    std::vector<Bytes>{h.wire.update_mob_effect(1, 0, 0, 0, 14), h.wire.remove_mob_effect(1, 0)},
                "a zero duration is announced and removed");
        const auto potion = h.wire.components().with_potion({}, potions::id("minecraft:healing").value(), {}).value();
        require(consume(potion.added().front(), false).empty(), "immediate healing has no duration packet");
        require(consume(stew(5, 101), true) ==
                    std::vector<Bytes>{h.wire.update_mob_effect(1, 5, 0, 101, 14), h.wire.remove_mob_effect(1, 5)},
                "the same effect in a stew keeps its declared duration");
    }
}

CIRCUIT_TEST("food component lethal remainders expire on respawn and reconnect unless inventory is kept") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool keep : {false, true}) {
            Dining h(version);
            h.advance({SetGameRule{"keepInventory", keep ? 1 : 0}});
            auto effects = Writer{}.boolean(false).boolean(false).varint(1).varint(6).varint(3).varint(40)
                .boolean(false).boolean(true).boolean(true).boolean(false).boolean(false).take();
            std::vector<ComponentPatch::Added> fields{
                {h.field("consumable"), script(0).take()},
                {h.field("use_remainder"), Writer{}.varint(1).varint(h.item(items::bowl)).varint(0).varint(0).take()},
                {h.field("potion_contents"), std::move(effects)}};
            ItemStack lethal{items::stone, 2, 0, ComponentPatch::make(h.bundle.protocol, std::move(fields), {}, {})};
            h.equip(lethal);
            h.use();
            h.advance();
            h.advance();
            const auto inv = h.engine->player(player).value();
            require(inv.avatar->living.dead, "the selected stack killed its owner");
            const auto frames = h.selected({h.packet("container_set_slot")});
            const auto bowl = h.item(items::bowl);
            const auto displayed = [&](const Bytes& frame) {
                auto packet = protocol::open_packet(frame).value();
                const auto window = packet.fields.varint().value();
                const auto state = packet.fields.varint().value();
                return window == 0 && frame == h.wire.container_slot(0, state, keep ? 37 : 36, {bowl, 1});
            };
            require(std::ranges::count_if(frames, displayed) == 1, "one bowl in the death menu");
            const auto retained = [&](const PlayerInventory& state) {
                return keep ? state.slots[36].item == items::stone && state.slots[36].count == 1 &&
                              state.slots[37] == ItemStack{items::bowl, 1} :
                              state.slots[36].empty() && state.slots[37].empty();
            };
            require(retained(inv), "the displayed bowl did not change the actual death drops");
            h.network.leave(h.id);
            h.advance();
            h.read = 0;
            h.join();
            h.advance();
            require(retained(h.engine->player(player).value()), "rejoining on the death screen");
            h.input(h.play("client_command").varint(0).take());
            h.advance();
            const auto restored = h.engine->player(player).value();
            require(!restored.avatar->living.dead && retained(restored), "respawn uses the authoritative slots");
            const auto inventories = h.selected({h.packet("container_set_content")});
            require(!inventories.empty(), "respawn includes a full inventory");
            if (!keep) {
                auto packet = protocol::open_packet(inventories.back()).value();
                const auto window = packet.fields.varint().value();
                const auto sequence = packet.fields.varint().value();
                require(window == 0 && inventories.back() == h.wire.container_content(0, sequence,
                    std::vector<server::WireStack>(player_slots), {}), "no temporary hand item in the full inventory");
            }
        }
    }
}

CIRCUIT_TEST("drinking a signed duration preserves ordinary tag 57 and never transfers elapsed use") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto drink = [](const Dining& h, int duration) {
            const auto raw = Writer{}.boolean(false).boolean(false).varint(1).varint(2).varint(0).varint(duration)
                .boolean(false).boolean(true).boolean(true).boolean(false).boolean(false).take();
            return ItemStack{items::potion, 1, 0,
                ComponentPatch::make(h.bundle.protocol, {{h.field("potion_contents"), raw}}, {}, {})};
        };
        for (const auto duration : {80, 0, -2, -1}) {
            Dining h(version, 0, true);
            const auto item = drink(h, duration);
            h.equip(item);
            h.use();
            for (int tick = 0; tick < 31; ++tick) h.advance();
            require(h.attempts.empty(), "a full drink still takes 32 ticks");
            h.advance();
            require(h.attempts.size() == 1 && h.attempts.front().stack == item &&
                    h.attempts.front().resolved == (duration <= 0) && h.attempts.front().with_components == (duration > 0),
                    "the command variant follows the actual duration");
            const auto actual = h.engine->player(player).value();
            require(actual.slots[hotbar_first] == ItemStack{items::glass_bottle, 1}, "one bottle returned");
            const int shown = duration == -2 && h.bundle.protocol == 772 ? 1 : duration;
            std::vector<Bytes> packets{h.wire.update_mob_effect(1, 2, 0, shown, 14)};
            const bool expired = duration == 0 || duration == -2;
            if (expired) packets.push_back(h.wire.remove_mob_effect(1, 2));
            require(h.selected({h.packet("update_mob_effect"), h.packet("remove_mob_effect")}) == packets,
                    "the official release controls the transient duration");
            const auto& active = actual.avatar->living.effects;
            require(expired ? active.empty() : active.size() == 1 && active.front().id == 2 &&
                    active.front().levels.front().duration == (duration == -1 ? -1 : 79),
                    "a transient level does not enter the next tick");
        }
        for (bool positive : {false, true}) {
            Dining h(version, 0, true);
            const auto original = drink(h, positive ? 80 : 0);
            const auto other = drink(h, positive ? 0 : 80);
            h.equip(original);
            h.use();
            for (int tick = 0; tick < 8; ++tick) h.advance();
            h.advance({SetPlayerSlot{player, hotbar_first, other}});
            for (int tick = 0; tick < 32; ++tick) h.advance();
            require(h.attempts.empty() && h.engine->player(player)->slots[hotbar_first] == other &&
                    h.engine->player(player)->avatar->living.effects.empty(), "changing the contents cancels either timer");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/splash_effects.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/contracts/instrument.hpp>
#include <algorithm>
#include <span>

namespace circuit::test::avatar {
namespace {
constexpr std::string_view group = "test:hands";

// Resolve a small pack without loading a jar in the player-clock tests.
// The separate instrument data cases cover all eight shipped definitions.
std::shared_ptr<server::ServerData> use_data(const char* version, int duration, float distance) {
    const auto protocol = BundleRegistry::select_for_replay(version, portal_rules).value()->protocol;
    auto data = std::make_shared<server::ServerData>();
    auto game = std::make_shared<GameData>();
    const auto* codec = protocol::ComponentCodec::for_protocol(protocol);
    game->splash_effects_of = [codec](const ItemStack& stack) { return server::splash_effects(*codec, stack); };
    auto sound = protocol::Writer{}.varint(0).string("test:horn").boolean(true).f32(distance).take();
    game->instrument_of = [protocol, duration, sound = std::move(sound)](const ItemStack& stack) -> std::optional<Instrument> {
        if (stack.item != items::goat_horn || (protocol == 772 && removes_instrument(stack.components))) return {};
        auto bytes = std::span<const std::byte>(sound);
        return Instrument{item_sound(protocol, bytes).value(), duration, 32.f, {}};
    };
    data->registries = *server::synced_registries(protocol);
    data->game = std::move(game);
    return data;
}

struct Play : Host {
    net::ConnId witness{};
    std::size_t offset{};
    int seq = 0;

    explicit Play(const char* version, int length = 140, float distance = 16, std::uint8_t mode = 0,
                  std::string_view rules = portal_rules)
        : Host(version, rules, nullptr, mode, false, use_data(version, length, distance), false, 2,
               false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        witness = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(witness, play("accept_teleportation").varint(1).take());
        tick();
    }
    void process() {
        // The fake clients do not answer keep-alive packets. These cases
        // advance the item clock while keeping wall time independent of
        // the cost of a simulation turn.
        sessions.process(network, out, *engine, {}, view::Sessions::Clock::time_point{});
        require(sessions.find(id) && sessions.find(witness), "both participants are connected");
    }
    void tick(std::vector<CommandBody> extra = {}) {
        process();
        for (auto& body : extra) queue.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }
    void equip(ItemStack first, ItemStack second = {}) {
        tick({SetPlayerSlot{player, hotbar_first, first}, SetPlayerSlot{player, offhand_slot, second}});
        selected({});
        selected(witness, offset, {});
    }
    ItemStack timed(std::uint16_t item, float seconds = .5f) const {
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto type = codec->type_id("use_cooldown").value();
        auto bytes = protocol::Writer{}.f32(seconds).boolean(true).string(group).take();
        auto patch = ComponentPatch::make(bundle.protocol, {{type, std::move(bytes)}}, {}, {});
        if (item == items::splash_potion || item == items::potion) patch = codec->with_potion(patch, 0, {}).value();
        return {item, 1, 0, patch};
    }
    void use(int hand = 0) { input(play("use_item").varint(hand).varint(++seq).f32(0).f32(0).take()); }
    void release() { input(play("player_action").varint(5).position({0, 0, 0}).i8(0).varint(0).take()); }
    void freeze() { sessions.ticking({5, true, 0}, view::Sessions::TickNotice::none, out); }
    void frozen_tick() {
        process();
        sessions.publish(*engine, out);
        out.flush();
    }
    Bytes flags(std::uint8_t value) const {
        server::Wire::PlayerData metadata{};
        metadata.living = value;
        return wire.player_data(sessions.find(id)->number, metadata);
    }
    Bytes ack() const { return wire.block_changed_ack(seq); }
    std::vector<Bytes> frames(bool other = false) {
        const std::vector types{packet("set_entity_data"), packet("entity_event"), packet("cooldown"),
                                packet("sound"), packet("sound_entity"), packet("block_changed_ack")};
        return other ? selected(witness, offset, types) : selected(types);
    }
    static bool same_sound(const Bytes& a, const Bytes& b) {
        return a.size() == b.size() && a.size() >= 8 &&
            std::ranges::equal(std::span(a).first(a.size() - 8), std::span(b).first(b.size() - 8));
    }
    Bytes glass(bool opening) const {
        using enum server::Wire::PlayerSound;
        return wire.player_sound(opening ? spyglass_start : spyglass_stop, spawn, 1, 1, 0);
    }
    Bytes horn(float distance) const {
        return protocol::Writer{}.varint(packet("sound_entity")).varint(0).string("test:horn").boolean(true)
            .f32(distance).varint(2).varint(sessions.find(id)->number).f32(2).f32(1).i64(0).take();
    }
};

CIRCUIT_TEST("a horn, a spyglass and a written book each count one use and stay in hand") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        const auto* codec = protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        const auto content = codec->type_id("written_book_content").value();
        auto book = protocol::Writer{}.string("t").u8(0).string("a").varint(0).varint(0).u8(0).take();
        for (auto item : {items::goat_horn, items::spyglass, items::written_book}) {
            ItemStack stack{item, 1};
            if (item == items::written_book) stack.components = ComponentPatch::make(h.bundle.protocol, {{content, book}}, {}, {});
            h.equip(stack);
            h.use();
            for (int i = 0; i < 5; ++i) h.tick();
            if (item == items::goat_horn) h.use(); // Still cooling down.
            h.release();
            h.tick();
            const auto inv = h.engine->player(player);
            require(inv->slots[hotbar_first] == stack && inv->statistics.get(StatisticKind::used, items::info(item)->name) == 1,
                    "one use, including after release");
        }
    }
}

CIRCUIT_TEST("instrument use keeps one spyglass arm and sends its two sounds only to listeners") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int hand : {0, 1}) {
        Play h(version);
        h.equip(h.timed(items::spyglass), h.timed(items::spyglass));
        h.use(hand);
        h.tick();
        const auto raised = h.flags(hand ? 3 : 1), lowered = h.flags(hand ? 2 : 0);
        require(h.frames() == std::vector<Bytes>{raised, h.ack()}, "only the arm and acknowledgement go to the user");
        auto sounds = h.frames(true);
        require(sounds.size() == 2 && h.same_sound(sounds[0], h.glass(true)) && sounds[1] == raised,
                "start precedes the raised arm");
        h.use(1 - hand);
        h.tick();
        sounds = h.frames(true);
        require(h.frames() == std::vector<Bytes>{h.ack()} && sounds.size() == 1 && h.same_sound(sounds[0], h.glass(true)),
                "the second start leaves the first hand in charge of release");
        h.release();
        h.tick();
        sounds = h.frames(true);
        require(h.frames() == std::vector<Bytes>{h.wire.cooldown(group, 10), lowered} && sounds.size() == 2 &&
                h.same_sound(sounds[0], h.glass(false)) && sounds[1] == lowered,
                "an explicit release charges the group and preserves the side bit");
        h.use(1 - hand);
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.ack()} && h.frames(true).empty(), "the other hand shares the cooldown");
    }
}

CIRCUIT_TEST("instrument use cancels a switched spyglass silently and leaves the off hand independent") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        h.equip(h.timed(items::spyglass), h.timed(items::spyglass));
        h.use();
        h.tick();
        h.frames(); h.frames(true);
        h.input(h.play("set_carried_item").i16(1).take());
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.flags(0)} && h.frames(true) == std::vector<Bytes>{h.flags(0)},
                "a hotbar switch is not a release");
        h.use(1);
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.flags(3), h.ack()}, "no cooldown from a switch");
        h.input(h.play("set_carried_item").i16(0).take());
        h.tick();
        require(h.frames().empty(), "the off hand remains raised");
        h.release();
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.wire.cooldown(group, 10), h.flags(2)}, "the original off hand releases");
    }
}

CIRCUIT_TEST("a goat horn counts one use while it is still playing") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        h.equip({items::goat_horn, 1}, {items::goat_horn, 1});
        h.use();
        for (int i = 0; i < 5; ++i) h.tick();
        const auto uses = [&] {
            return h.engine->player(player)->statistics.get(StatisticKind::used, "minecraft:goat_horn");
        };
        require(uses() == 1 && h.engine->player(player)->slots[hotbar_first] == ItemStack{items::goat_horn, 1},
                "the recorded five-turn performance keeps the horn and counts its use");
        h.release();
        h.use(1);
        h.tick();
        require(uses() == 1, "neither the release nor a blocked second horn counts again");
    }
}

CIRCUIT_TEST("instrument use freezes the world without freezing either horn clock") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool stop : {false, true}) {
        Play h(version, 3, -8.f);
        h.equip(h.timed(items::goat_horn), h.timed(items::spyglass));
        h.freeze();
        const auto time = h.engine->time();
        h.use(); h.use(); h.use(1);
        h.frozen_tick();
        require(h.frames() == std::vector<Bytes>{h.wire.cooldown(group, 3), h.flags(1), h.ack()},
                "one sound and the highest sequence for a shared group");
        const auto peer = h.frames(true);
        require(peer.size() == 2 && h.same_sound(peer[0], h.horn(-8)) && peer[1] == h.flags(1),
                "one entity sound uses the complete holder and its absolute audible radius");
        if (stop) h.release();
        h.frozen_tick();
        require(h.frames() == (stop ? std::vector<Bytes>{h.flags(0)} : std::vector<Bytes>{}), "early release only lowers the arm");
        h.use(1);
        h.frozen_tick();
        std::vector<Bytes> end{h.ack()};
        if (!stop) end.push_back(h.wire.entity_event(h.sessions.find(h.id)->number, 9));
        end.push_back(h.wire.cooldown(group, stop ? 0 : 10));
        require(h.frames() == end, "completion can replace the expiring horn cooldown");
        if (!stop) {
            h.frozen_tick();
            require(h.frames() == std::vector<Bytes>{h.flags(0)}, "the completed hand clears at the next publication");
            for (int i = 0; i < 8; ++i) h.frozen_tick();
            require(h.frames() == std::vector<Bytes>{h.wire.cooldown(group, 0)}, "the replacement includes its first turn");
        }
        h.use(1);
        h.frozen_tick();
        require(h.engine->time() == time && h.frames() == std::vector<Bytes>{h.flags(3), h.ack()}, "other hand available");
    }
}

CIRCUIT_TEST("instrument use needs a live horn definition and respects a strict zero sound radius") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version, 140, 0);
        const auto type = protocol::ComponentCodec::for_protocol(h.bundle.protocol)->type_id("instrument").value();
        const ItemStack remove{items::goat_horn, 1, 0, ComponentPatch::make(h.bundle.protocol, {}, {type}, {})};
        if (h.bundle.protocol == 772) {
            h.equip(remove, {items::goat_horn, 1});
            h.use();
            h.tick();
            require(h.frames() == std::vector<Bytes>{h.ack()} && h.frames(true).empty(), "no definition, no fallback sound");
        } else h.equip({}, remove);
        h.use(1);
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.wire.cooldown("minecraft:goat_horn", 140), h.flags(3), h.ack()} &&
                h.frames(true) == std::vector<Bytes>{h.flags(3)}, "zero radius excludes even a listener at the same point");
    }
}

CIRCUIT_TEST("instrument use counts a full spyglass hold on the frozen player clock") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        h.equip(h.timed(items::spyglass));
        h.freeze();
        h.use();
        for (int turn = 1; turn < 1200; ++turn) h.frozen_tick();
        require(h.frames() == std::vector<Bytes>{h.flags(1), h.ack()}, "still using at 1199 turns");
        h.frozen_tick();
        h.frozen_tick();
        require(h.frames() == std::vector<Bytes>{h.wire.entity_event(h.sessions.find(h.id)->number, 9),
                                           h.wire.cooldown(group, 10), h.flags(0)}, "full use, cooldown and lowered hand");
    }
}

CIRCUIT_TEST("shared cooldown rounds fractional turns and charges only the first paid release in a batch") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool paused : {false, true}) {
        Play h(version);
        h.equip(h.timed(items::spyglass, .04999f), h.timed(items::spyglass, .075f));
        if (paused) h.freeze();
        for (int hand : {0, 1}) {
            h.use(hand); h.release(); h.use(hand); h.release();
            if (paused) h.frozen_tick();
            else h.tick();
            std::vector<Bytes> expected{h.wire.cooldown(group, hand)};
            if (!hand) expected.push_back(h.wire.cooldown(group, 0));
            expected.push_back(h.flags(hand ? 2 : 0));
            expected.push_back(h.ack());
            expected.push_back(h.wire.cooldown(group, 0));
            require(h.frames() == expected, "sub-tick uses may repeat and expire after acknowledgement");
        }
    }
}

CIRCUIT_TEST("shared cooldown starts between the projectile appearance and the hand debit") {
    using enum TraceKind;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const bool creative = std::string_view(version) == "java-1.21.8";
        for (const auto& [kind, tone] : {std::pair{items::ender_pearl, pearl_throw_sound},
                                         std::pair{items::snowball, snowball_throw_sound},
                                         std::pair{items::egg, egg_throw_sound},
                                         std::pair{items::experience_bottle, bottle_throw_sound},
                                         std::pair{items::splash_potion, splash_throw_sound}}) {
            // A pearl landing can require a teleport acknowledgement
            // several turns later. Keep independent launches in fresh worlds.
            Play h(version, 140, 16, creative);
            h.network.receive(h.witness, h.play("move_player_pos_rot").f64(-2.5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
            h.equip(h.timed(kind, .1f), h.timed(items::spyglass));
            h.use(); h.use(1);
            h.tick();
            const auto frames = h.selected({h.packet("add_entity"), h.packet("cooldown"), h.packet("container_set_content"),
                                            h.packet("block_changed_ack")});
            require(std::ranges::count(h.engine->events(), tone, &TraceRecord::kind) == 1 &&
                    frames.size() == (creative ? 3u : 4u) && protocol::open_packet(frames.front())->id == h.packet("add_entity") &&
                    frames[1] == h.wire.cooldown(group, 2) && frames.back() == h.ack(), "one ordered launch");
            require(h.engine->player(player)->slots[hotbar_first].empty() != creative &&
                    h.selected(h.witness, h.offset, {h.packet("cooldown")}).empty(), "only the user sees the cooldown");
            h.use(1);
            h.tick();
            require(h.selected({h.packet("cooldown"), h.packet("block_changed_ack")}) ==
                    std::vector<Bytes>{h.ack(), h.wire.cooldown(group, 0)}, "two paid player turns");
        }
    }
}

CIRCUIT_TEST("wind charges share ten player turns across hands unless the default is replaced or removed") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        h.equip({items::wind_charge, 2}, {items::wind_charge, 2});
        h.use(); h.use(1);
        h.tick();
        const auto timer = h.wire.cooldown("minecraft:wind_charge", 10);
        const auto cooldown = h.packet("cooldown");
        require(h.selected({cooldown}) == std::vector<Bytes>{timer} &&
                h.selected(h.witness, h.offset, {cooldown}).empty() &&
                std::ranges::count(h.engine->events(), TraceKind::wind_throw, &TraceRecord::kind) == 1 &&
                h.engine->player(player)->slots[hotbar_first].count == 1, "one launch and one private cooldown");
        for (int turn = 2; turn <= 10; ++turn) {
            h.use(1);
            h.tick();
            require(h.engine->player(player)->slots[offhand_slot].count == 2, "offhand still blocked");
        }
        require(h.selected({cooldown}) == std::vector<Bytes>{h.wire.cooldown("minecraft:wind_charge", 0)},
                "the launch turn counts toward expiry");
        h.use(1);
        h.tick();
        require(h.selected({cooldown}) == std::vector<Bytes>{timer} &&
                h.engine->player(player)->slots[offhand_slot].count == 1, "the other hand can throw again");

        Play custom(version);
        const auto type = custom.wire.components().type_id("use_cooldown").value();
        const auto remove = ComponentPatch::make(custom.bundle.protocol, {}, {type}, {});
        custom.equip({items::wind_charge, 2, 0, remove}, custom.timed(items::wind_charge, .1f));
        custom.use(); custom.use(); custom.use(1);
        custom.tick();
        require(custom.selected({cooldown}) == std::vector<Bytes>{custom.wire.cooldown(group, 2)} &&
                std::ranges::count(custom.engine->events(), TraceKind::wind_throw, &TraceRecord::kind) == 3,
                "only the explicit group starts a timer");
    }
}

CIRCUIT_TEST("shared cooldown releases a rejected reservation and honors a removed pearl default") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        h.equip(h.timed(items::egg), h.timed(items::spyglass));
        h.queue.admit(SetPlayerSlot{player, hotbar_first, {}}).value();
        h.use(); h.use(1);
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.ack()}, "a rejected reservation neither starts nor leaks a timer");
        h.use(1);
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.flags(3), h.ack()}, "the other item is then usable");
        h.release();
        const auto type = protocol::ComponentCodec::for_protocol(h.bundle.protocol)->type_id("use_cooldown").value();
        const auto remove = ComponentPatch::make(h.bundle.protocol, {}, {type}, {});
        h.equip({items::ender_pearl, 1, 0, remove}, {items::ender_pearl, 1, 0, remove});
        h.use(); h.use(1);
        h.tick();
        require(h.selected({h.packet("cooldown")}).empty() &&
                std::ranges::count(h.engine->events(), TraceKind::pearl_throw_sound, &TraceRecord::kind) == 2,
                "the two hands no longer reserve the built-in group");
    }
}

CIRCUIT_TEST("shared cooldown waits for a committed bow shot and keeps the arrow and bow slot updates") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        h.network.receive(h.witness, h.play("move_player_pos_rot").f64(-2.5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
        h.equip(h.timed(items::bow), {items::arrow, 2});
        h.use();
        h.tick();
        h.release();
        h.tick();
        require(h.selected({h.packet("cooldown")}).empty() && h.engine->player(player)->slots[offhand_slot].count == 2,
                "a short draw has no cost");
        h.use();
        for (int i = 0; i < 20; ++i) h.tick();
        require(h.selected({h.packet("cooldown")}).empty(), "no charge while drawing");
        h.release();
        h.tick();
        const auto frames = h.selected({h.packet("sound"), h.packet("cooldown"), h.packet("container_set_content"),
                                        h.packet("container_set_slot")});
        require(frames.size() == 4 && protocol::open_packet(frames[0])->id == h.packet("sound") &&
                frames[1] == h.wire.cooldown(group, 10) &&
                protocol::open_packet(frames[2])->id == h.packet("container_set_slot") &&
                protocol::open_packet(frames[3])->id == h.packet("container_set_slot"),
                "shot, cooldown and two changed slots");
    }
}

CIRCUIT_TEST("shared cooldown follows the equip sound and blocks the other hand until its deadline") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        h.equip(h.timed(items::iron_helmet, .1f), h.timed(items::egg));
        h.use(); h.use(1);
        h.tick();
        const auto frames = h.selected({h.packet("sound"), h.packet("cooldown"), h.packet("container_set_content"),
                                        h.packet("block_changed_ack")});
        require(frames.size() == 4 && protocol::open_packet(frames[0])->id == h.packet("sound") &&
                frames[1] == h.wire.cooldown(group, 2) && protocol::open_packet(frames[2])->id == h.packet("container_set_content") &&
                frames[3] == h.ack(), "gear sound precedes the cooldown and inventory");
        h.use(1);
        h.tick();
        require(h.engine->player(player)->slots[offhand_slot].item == items::egg &&
                h.selected({h.packet("cooldown")}) == std::vector<Bytes>{h.wire.cooldown(group, 0)}, "still blocked");
        h.use(1);
        h.tick();
        require(h.selected({h.packet("cooldown")}) == std::vector<Bytes>{h.wire.cooldown(group, 10)}, "the egg is now usable");
    }
}

CIRCUIT_TEST("shared cooldown is paid on completed food, milk and potion use") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        for (const auto kind : {items::golden_apple, items::milk_bucket, items::potion}) {
            h.equip(h.timed(kind, .1f), h.timed(items::spyglass));
            h.use();
            h.tick();
            h.release();
            h.tick();
            require(h.selected({h.packet("cooldown")}).empty(), "an interrupted use costs nothing");
            h.use();
            for (int i = 0; i < 31; ++i) h.tick();
            require(h.selected({h.packet("cooldown")}).empty(), "one turn remains");
            h.tick();
            require(h.selected({h.packet("entity_event"), h.packet("cooldown")}) ==
                    std::vector<Bytes>{h.wire.entity_event(h.sessions.find(h.id)->number, 9), h.wire.cooldown(group, 2)},
                    "finish before the paid duration");
            h.use(1);
            h.tick();
            require(h.selected({h.packet("cooldown"), h.packet("block_changed_ack")}) ==
                    std::vector<Bytes>{h.ack(), h.wire.cooldown(group, 0)}, "no spyglass start in the final turn");
        }
    }
}

CIRCUIT_TEST("shared cooldown snapshots a block click even when the group expires before the world advances") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        const BlockPos target{0, 0, 2};
        const auto dirt = registry::find_block(h.bundle.schema.content_release, "dirt").value();
        const auto state = BlockState::registered(registry::block(dirt).default_state);
        h.tick({place(target, state)});
        h.equip(h.timed(items::iron_hoe), h.timed(items::spyglass, .05f));
        const auto click = [&] {
            h.input(h.play("use_item_on").varint(0).position({0, 0, 2}).varint(1)
                     .f32(.5f).f32(1).f32(.5f).boolean(false).boolean(false).varint(++h.seq).take());
        };
        h.freeze();
        h.use(1);
        h.release();
        click();
        h.frozen_tick();
        require(h.selected({h.packet("cooldown")}) == std::vector<Bytes>{h.wire.cooldown(group, 1), h.wire.cooldown(group, 0)},
                "the player timer has expired");
        int clicks = 0;
        (void)h.queue.all_pending([&](auto, const CommandBody& body, auto) {
            if (const auto* action = contracts::get_if<PlayerUse>(&body)) {
                require(action->cooling && action->slot == hotbar_first, "the server recorded a cooling hand");
                ++clicks;
            }
            return true;
        });
        require(clicks == 1, "one pending block interaction");
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.tick();
        require(h.engine->block(level, target) == state && !h.engine->player(player)->slots[hotbar_first].damage,
                "the held click still cannot till");
        click();
        h.tick();
        require(h.engine->block(level, target) != state && h.engine->player(player)->slots[hotbar_first].damage == 1,
                "a fresh click is allowed");
    }
}

CIRCUIT_TEST("shared cooldown reports a saturated timer and clears a wrapped deadline on the same player turn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version, INT32_MAX);
        h.equip(h.timed(items::spyglass, 1e10f), {items::goat_horn, 1});
        for (int hand : {0, 1}) {
            const auto key = hand ? "minecraft:goat_horn" : group;
            h.use(hand);
            h.release();
            h.tick();
            require(h.selected({h.packet("cooldown"), h.packet("block_changed_ack")}) ==
                        std::vector<Bytes>{h.wire.cooldown(key, INT32_MAX), h.ack(), h.wire.cooldown(key, 0)},
                    "the client sees the full duration and then its expiry");
        }
    }
}

CIRCUIT_TEST("shared cooldown clears on death and respawn even with retained items") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play h(version);
        h.tick({SetGameRule{"keepInventory", 1}});
        h.equip(h.timed(items::spyglass, 100.f), h.timed(items::egg));
        h.use();
        h.release();
        h.tick();
        require(h.selected({h.packet("cooldown")}) == std::vector<Bytes>{h.wire.cooldown(group, 2000)}, "long timer");
        h.tick({PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}});
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        h.confirm(2);
        h.tick();
        require(!h.engine->player(player)->avatar->living.dead && h.engine->player(player)->slots[offhand_slot].item == items::egg,
                "respawn with a retained offhand egg");
        h.use(1);
        h.tick();
        require(h.selected({h.packet("cooldown")}) == std::vector<Bytes>{h.wire.cooldown(group, 10)},
                "the new body starts with a fresh clock");
    }
}

CIRCUIT_TEST("shared cooldown leaves earlier player rules and spectators free of new item effects") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        Play h(version, 140, 16, rules == portal_rules ? 3 : 0, rules);
        h.equip(h.timed(items::goat_horn), h.timed(items::spyglass));
        h.use(); h.use(1);
        h.tick();
        require(h.selected({h.packet("cooldown"), h.packet("sound_entity"), h.packet("sound")}).empty() &&
                h.selected(h.witness, h.offset, {h.packet("sound_entity"), h.packet("sound")}).empty(),
                "no modern horn, spyglass or group feedback");
    }
}

} // namespace
} // namespace circuit::test::avatar

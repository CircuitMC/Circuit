// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/sound_seed.hpp"
#include "avatar_fixture.hpp"
#include "../../src/server/consumption.hpp"
#include "../../src/server/splash_effects.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <bit>

namespace circuit::test::avatar {
namespace {
const protocol::ComponentCodec& components(const char* version) {
    const auto protocol = BundleRegistry::select_for_replay(version, portal_rules).value()->protocol;
    return *protocol::ComponentCodec::for_protocol(protocol);
}

std::shared_ptr<server::ServerData> potions_for(const protocol::ComponentCodec& codec) {
    auto result = std::make_shared<server::ServerData>();
    auto data = std::make_shared<GameData>();
    data->splash_effects_of = [&codec](const ItemStack& stack) { return server::splash_effects(codec, stack); };
    data->lingering_effects_of = [&codec](const ItemStack& stack) { return server::thrown_effects(codec, stack, true); };
    data->item_effects_of = [&codec](const ItemStack& stack) { return server::consumed_effects(codec, stack); };
    result->registries = *server::synced_registries(codec.protocol());
    result->game = std::move(data);
    return result;
}

struct Splash : Host {
    net::ConnId witness{};
    std::size_t offset{};
    const protocol::ComponentCodec& codec;

    explicit Splash(const char* version, std::uint8_t mode = 0, std::string_view rules = portal_rules,
                    view::ChunkProjection camera = view::ChunkProjection::current, const WorldDump* state = nullptr)
        : Host(version, rules, state, mode, false, potions_for(components(version)), false, 2, false,
               engine_under_test(), std::numeric_limits<std::size_t>::max(), camera), codec(components(version)) {
        join();
        const auto peer = network.connect(bundle.protocol);
        witness = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(witness, play("accept_teleportation").varint(1).take());
        tick();
        network.receive(witness, play("move_player_pos_rot").f64(-2.5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
    }
    ItemStack potion(std::string_view name, std::uint16_t item = items::splash_potion) const {
        return {item, 1, 0, codec.with_potion({}, potions::id(name).value(), {}).value()};
    }
    void equip(ItemStack main, ItemStack other = {}) {
        tick({SetPlayerSlot{player, hotbar_first, main}, SetPlayerSlot{player, offhand_slot, other}});
        selected({});
        selected(witness, offset, {});
    }
    void use(int sequence, int hand = 0, float pitch = 20) {
        input(play("use_item").varint(hand).varint(sequence).f32(0).f32(pitch).take());
    }
    std::vector<Bytes> launch(bool peer) {
        const std::vector types{packet("bundle_delimiter"), packet("sound"), packet("add_entity"),
                                packet("set_entity_data"), packet("set_entity_motion"), packet("move_entity_pos"),
                                packet("container_set_content"), packet("container_set_slot"), packet("block_changed_ack")};
        auto frames = peer ? selected(witness, offset, types) : selected(types);
        std::erase_if(frames, [&](const Bytes& bytes) {
            auto p = protocol::open_packet(bytes).value();
            return (p.id == packet("set_entity_data") || p.id == packet("set_entity_motion") ||
                    p.id == packet("move_entity_pos")) && p.fields.varint().value() <= 2;
        });
        return frames;
    }
};

CIRCUIT_TEST("shared cooldown accepts only validated splash overrides without changing water contents") {
    for (const auto protocol : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
        const auto type = codec.type_id("use_cooldown").value();
        const auto contents = codec.with_potion({}, potions::id("minecraft:water").value(), {}).value();
        const auto& water = contents.added().front();
        const auto inspect = [&](ComponentPatch patch) {
            return server::splash_effects(codec, {items::splash_potion, 1, 0, std::move(patch)});
        };
        const auto timed = [&](float seconds) {
            auto bytes = protocol::Writer{}.f32(seconds).boolean(true).string("test:hands").take();
            return inspect(ComponentPatch::make(protocol, {{type, std::move(bytes)}, water}, {}, {}));
        };
        const auto plain = inspect(contents).value();
        const auto positive = timed(.1f).value();
        const auto removed = inspect(ComponentPatch::make(protocol, {water}, {type}, {})).value();
        require(plain.water && positive.water && removed.water && positive.effects.empty() && removed.effects.empty() &&
                positive.color == plain.color && removed.color == plain.color, "same water splash");
        require(!timed(0.f) && !timed(-1.f) && !timed(std::numeric_limits<float>::infinity()) &&
                !inspect(ComponentPatch::make(protocol, {water}, {codec.type_id("custom_name").value()}, {})),
                "invalid durations and unrelated removals are rejected");
    }
}

CIRCUIT_TEST("splash potion launches show one complete stack and a versioned projectile to both players") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t mode : {0, 1, 2}) {
        Splash h(version, mode);
        const bool legacy = h.bundle.protocol == 769, off = mode == 2;
        const auto flask = mode == 1 ? ItemStack{items::splash_potion, 1} : h.potion("minecraft:swiftness");
        h.equip(off ? ItemStack{} : flask, off ? flask : ItemStack{});
        h.use(9, off);
        h.tick();
        const auto& events = h.engine->events();
        const auto sound = std::ranges::find(events, TraceKind::splash_throw_sound, &TraceRecord::kind);
        require(sound != events.end(), "committed potion launch");
        const auto initial = h.engine->appearance(level, {sound->a}).value();
        const auto& shot = initial.splash().thrown.value();
        require(shot.owner == player && shot.projectile == flask && initial.velocity.z > .47 && initial.velocity.z < .53,
                "the flight retains the complete item and its own aim");
        const auto actor = h.launch(false), watcher = h.launch(true);
        const auto id = protocol::open_packet(watcher.at(2))->fields.varint().value();
        const auto spawn = h.wire.spawn_entity(id, {initial.uuid.high, initial.uuid.low}, legacy ? 99 : 100,
            initial.position, shot.pitch, shot.yaw, 0, h.sessions.find(h.id)->number, initial.velocity);
        const auto meta = h.wire.item_metadata(id, {legacy ? 1210 : 1239, 1, 0, flask.components});
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound->c));
        const Bytes delimiter{std::byte{0}};
        std::vector<Bytes> expected{h.wire.splash_sound(4, 0, 4, pitch, server::scatter(1)), delimiter, spawn, meta};
        if (legacy) expected.push_back(h.wire.entity_motion(id, initial.velocity));
        expected.push_back(delimiter);
        const auto receipt = expected.size();
        expected.push_back(protocol::Writer().varint(h.packet("move_entity_pos")).varint(id)
            .i16(0).i16(0).i16(0).boolean(false).take());
        expected.push_back(meta);
        require(watcher == expected, "the witness gets the bundle and initial movement without an inventory update");
        if (mode != 1) {
            auto window = protocol::open_packet(actor.at(receipt)).value();
            require(window.id == h.packet("container_set_content") && window.fields.varint() == 0, "private inventory");
            std::vector<server::WireStack> slots(player_slots);
            expected.insert(expected.begin() + receipt, h.wire.container_content(0, window.fields.varint().value(), slots, {}));
        }
        expected.push_back(h.wire.block_changed_ack(9));
        require(actor == expected && h.engine->player(player)->slots[off ? offhand_slot : hotbar_first] ==
                    (mode == 1 ? flask : ItemStack{}), "only survival and adventure pay for the throw");
    }
}

CIRCUIT_TEST("lingering potion uses the neutral throw sound and sends a distinct modern entity") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t mode : {0, 1, 2}) {
        Splash h(version, mode);
        const bool old = h.bundle.protocol == 769, off = mode == 2;
        const auto flask = h.potion("minecraft:harming", items::lingering_potion);
        h.equip(off ? ItemStack{} : flask, off ? flask : ItemStack{});
        h.use(9, off);
        h.tick();
        const auto& events = h.engine->events();
        const auto sound = std::ranges::find(events, TraceKind::lingering_throw_sound, &TraceRecord::kind);
        require(sound != events.end(), "committed lingering launch");
        const auto initial = h.engine->appearance(level, {sound->a}).value();
        const auto& shot = initial.splash().thrown.value();
        require(initial.splash().lingering && shot.owner == player && shot.projectile == flask,
                "one full potion stack in flight");
        const auto watcher = h.launch(true);
        const auto id = protocol::open_packet(watcher.at(2))->fields.varint().value();
        auto packet = protocol::open_packet(watcher.front()).value();
        require(packet.id == h.packet("sound") && packet.fields.varint() == (old ? 808 : 845) &&
                packet.fields.varint() == 6 && packet.fields.i32() == 4 && packet.fields.i32() == 0 &&
                packet.fields.i32() == 4 && packet.fields.f32() == .5f, "neutral sound at feet");
        require(watcher.at(2) == h.wire.spawn_entity(id, {initial.uuid.high, initial.uuid.low}, old ? 99 : 101,
                initial.position, shot.pitch, shot.yaw, 0, h.sessions.find(h.id)->number, initial.velocity) &&
                watcher.at(3) == h.wire.item_metadata(id, {old ? 1213 : 1242, 1, 0, flask.components}),
                "the liquid item remains distinct on both releases");
        const auto slot = off ? offhand_slot : hotbar_first;
        require(h.engine->player(player)->slots[slot] == (mode == 1 ? flask : ItemStack{}),
                "only creative keeps the bottle");
    }
}

CIRCUIT_TEST("splash potion admission accounts for a pending debit without blocking the other hand or creative") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int test : {0, 1, 2, 3, 4, 5}) {
        const bool creative = test == 1, both = test == 2;
        Splash h(version, creative ? 1 : test == 3 ? 3 : 0, test == 4 ? player_rules : portal_rules,
                 test == 5 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
        const auto speed = h.potion("minecraft:swiftness");
        const auto leaps = h.potion("minecraft:leaping");
        h.equip(speed, leaps);
        h.use(1); h.use(2, both);
        h.tick();
        const auto count = test > 2 ? 0u : creative || both ? 2u : 1u;
        const auto& events = h.engine->events();
        require(std::ranges::count(events, TraceKind::splash_throw_sound, &TraceRecord::kind) == count,
                "every successful throw sounds once");
        const auto slots = h.engine->player(player)->slots;
        require(slots[hotbar_first] == (count && !creative ? ItemStack{} : speed) &&
                slots[offhand_slot] == (both ? ItemStack{} : leaps), "no duplicate cost or accidental hand swap");
        const std::vector types{h.packet("sound"), h.packet("add_entity"), h.packet("container_set_content"),
                                h.packet("block_changed_ack")};
        const auto actor = h.selected(types), other = h.selected(h.witness, h.offset, types);
        require(other.size() == 2 * count && actor.size() == other.size() + (creative ? 0u : count) + (test == 5 ? 2u : 1u) &&
                actor.back() == h.wire.block_changed_ack(2), "one public launch per item and a private acknowledgement");
    }
}

CIRCUIT_TEST("a splash potion in the other hand does not stop an active drink") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Splash h(version);
        const auto drink = h.potion("minecraft:night_vision", items::potion);
        h.equip(h.potion("minecraft:swiftness"), drink);
        h.use(1, 1); h.use(2);
        h.tick();
        const auto slots = h.engine->player(player)->slots;
        require(slots[hotbar_first].empty() && slots[offhand_slot] == drink, "drink untouched on launch");
        const auto frames = h.selected({h.packet("add_entity"), h.packet("container_set_content"),
                                        h.packet("container_set_slot"), h.packet("block_changed_ack")});
        require(frames.size() == 3 && protocol::open_packet(frames.front())->id == h.packet("add_entity") &&
                protocol::open_packet(frames[1])->id == h.packet("container_set_slot") &&
                frames.back() == h.wire.block_changed_ack(2), "slot update replaces the full menu during the drink");
        for (int i = 0; i < 32; ++i) h.tick();
        require(h.engine->player(player)->slots[offhand_slot].item == items::glass_bottle, "drink finishes normally");
    }
}
WorldDump contact(const char* version, std::initializer_list<std::string_view> names,
                  float health = 20, bool creatures = false) {
    Host seed(version, portal_rules);
    seed.tick({ticket(7, {}, 1), SetDifficulty{2}, SetGameRule{"doMobLoot", 0},
               SetGameRule{"naturalRegeneration", 0}, place({2, -1, 0}, blocks::stone())});
    auto state = seed.engine->dump();
    auto& body = state.players.emplace_back();
    body.player = player;
    auto& avatar = body.avatar.emplace();
    avatar.position = spawn;
    avatar.game_mode = creatures ? 1 : 0;
    avatar.living.health = health;
    const auto add = [&](EntityKind kind, Vec3 at) -> Entity& {
        auto& e = state.level(level).entities.emplace_back(kind);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {99, e.id.value};
        e.position = at;
        e.seeded = true;
        e.own_random = 412;
        return e;
    };
    if (creatures) {
        for (double z : {1.5, 2.5}) {
            auto& e = add(EntityKind::endermite, {2.5, 0, z});
            e.on_ground = true;
            e.velocity.y = -.0784000015258789;
            e.endermite().health = 1;
        }
    }
    const auto& codec = components(version);
    for (auto name : names) {
        auto& flight = add(EntityKind::splash, {2.5, .75, .5});
        flight.velocity = {0, -.5, 0};
        const auto contents = codec.with_potion({}, potions::id(name).value(), {}).value();
        flight.splash().thrown = SnowballThrow{player, 0, 90, true, {items::splash_potion, 1, 0, contents}};
    }
    return state;
}

std::vector<int> arrivals(Host& h, std::size_t count) {
    h.join();
    h.tick();
    const auto login = h.selected({h.packet("add_entity")});
    require(login.size() == count, "one initial appearance per body");
    std::vector<int> result(count + 1);
    for (const auto& packet : login) {
        auto fields = protocol::open_packet(packet)->fields;
        const auto id = fields.varint().value();
        const auto uuid = fields.uuid().value();
        require(uuid.high == 99 && uuid.low && uuid.low <= count && !result[uuid.low], "distinct entity identity");
        result[uuid.low] = id;
    }
    h.tick();
    return result;
}

CIRCUIT_TEST("splash quenching plays before the break and includes the burning player only on the newer release") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto state = contact(version, {"minecraft:water"});
        state.players.front().avatar->living.fire_ticks = 97;
        auto& peer = state.players.emplace_back();
        peer.player = {2, 9};
        auto& other = peer.avatar.emplace();
        other.position = {-.5, 0, .5};
        other.living.fire_ticks = 97;
        other.game_mode = 0;
        Host h(version, portal_rules, &state, 0, false, potions_for(components(version)), false, 2, false, engine_under_test());
        h.join();
        auto bob = h.network.connect(h.bundle.protocol);
        h.network.admit({bob, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(bob->id(), offset, {});
        h.tick();
        const std::vector events{h.packet("sound"), h.packet("level_event"), h.packet("remove_entities")};
        const auto self = h.selected(events);
        const auto witness = h.selected(bob->id(), offset, events);
        const bool old = h.bundle.protocol == 769;
        const auto sound = [&](const Bytes& frame, int x) {
            auto input = protocol::open_packet(frame).value();
            auto& in = input.fields;
            require(input.id == h.packet("sound") && in.varint() == (old ? 604 : 617) && in.varint() == 7 &&
                    in.i32() == x && in.i32() == 0 && in.i32() == 4 && in.f32() == .7f, "the burning player's feet");
            const auto pitch = in.f32().value();
            require(pitch >= 1.2f && pitch <= 2.f && in.remaining() == 8, "pitch and sound seed");
        };
        const std::size_t count = old ? 1 : 2;
        for (const auto* list : {&self, &witness}) {
            require(list->size() == count + 2 && protocol::open_packet(list->at(count))->id == h.packet("level_event") &&
                    protocol::open_packet(list->back())->id == h.packet("remove_entities"), "one burst after the sounds");
        }
        sound(self.front(), old ? -4 : 4);
        sound(witness.front(), 4);
        if (!old) {
            sound(self[1], -4);
            require(self == witness, "one shared sound per quench");
        }
        h.tick();
        require(h.selected(events).empty() && h.selected(bob->id(), offset, events).empty(),
                "ordinary extinguishing does not duplicate the splash");
    }
}

CIRCUIT_TEST("splash quenching leaves old player rules free of water projectile feedback") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Splash h(version, 0, player_rules);
        const auto water = h.potion("minecraft:water");
        h.equip(water);
        h.use(1, 0, 90);
        h.tick();
        require(h.engine->player(player)->slots[hotbar_first] == water &&
                of_kind(h.engine->events(), TraceKind::splash_extinguished).empty() &&
                h.selected({h.packet("sound"), h.packet("add_entity"), h.packet("level_event")}).empty(),
                "no v15 flight, spend or sound on the historical rules");
    }
}

CIRCUIT_TEST("splash effects appear in contact order with the observed duration before each break") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto state = contact(version, {"minecraft:swiftness", "minecraft:long_swiftness"});
        Host h(version, portal_rules, &state, 0, false, potions_for(components(version)), false, 2, false, engine_under_test());
        const auto ids = arrivals(h, 2);
        const auto self = h.sessions.find(h.id)->number;
        const bool legacy = h.bundle.protocol == 769;
        const auto first = h.wire.update_mob_effect(self, 0, 0, legacy ? 1800 : 2183, 14);
        const auto next = h.wire.update_mob_effect(self, 0, 0, legacy ? 4800 : 5820, 6);
        const auto effect = h.wire.level_event(2002, {2, 0, 0}, -13374465);
        const std::vector types{protocol::open_packet(first)->id, h.packet("level_event"), h.packet("remove_entities")};
        const std::vector<Bytes> expected{first, effect, h.wire.remove_entities({ids[1]}),
                                          next, effect, h.wire.remove_entities({ids[2]})};
        require(h.selected(types) == expected, "two effect packets retain the individual dose and addition flag");
        h.tick();
        require(h.selected(types).empty(), "the following countdown does not replay a splash");
    }
}

CIRCUIT_TEST("splash healing and indirect magic retire their source before the private health update") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool heal : {false, true}) {
        const auto state = contact(version, {heal ? "minecraft:healing" : "minecraft:harming"}, 12);
        Host h(version, portal_rules, &state, 0, false, potions_for(components(version)), false, 2, false, engine_under_test());
        const auto ids = arrivals(h, 1);
        const auto self = h.sessions.find(h.id)->number;
        const auto hp = heal ? 14.f : h.bundle.protocol == 769 ? 9.f : 8.f;
        const auto angle = h.wire.hurt_animation(self, 0);
        const auto frames = h.selected({h.packet("level_event"), h.packet("damage_event"), h.packet("remove_entities"),
                                        h.packet("set_health"), protocol::open_packet(angle)->id,
                                        protocol::open_packet(h.wire.update_mob_effect(self, 0, 0, 1, 0))->id});
        std::vector<Bytes> expected;
        if (!heal) {
            const auto& events = h.engine->events();
            const auto hit = std::ranges::find(events, TraceKind::player_hurt, &TraceRecord::kind);
            require(hit != events.end(), "one indirect injury");
            expected.push_back(h.wire.damage_event(self, 23, self, ids[1]));
            expected.push_back(h.wire.hurt_animation(self, std::bit_cast<float>(std::uint32_t(hit->c >> 32))));
        }
        expected.push_back(h.wire.level_event(2007, {2, 0, 0}, heal ? -515037 : -5675670));
        expected.push_back(h.wire.remove_entities({ids[1]}));
        expected.push_back(h.wire.set_health(hp, 20, 5));
        require(frames == expected && h.engine->player(player)->avatar->living.health == hp,
                "instant levels do not occupy a visible effect slot");
    }
}

CIRCUIT_TEST("one splash retires several endermites in order without embedding an arrow") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto state = contact(version, {"minecraft:harming"}, 20, true);
        Host h(version, portal_rules, &state, 1, false, potions_for(components(version)), false, 2, false, engine_under_test());
        const auto ids = arrivals(h, 3);
        const auto self = h.sessions.find(h.id)->number;
        const auto frames = h.selected({h.packet("level_event"), h.packet("damage_event"), h.packet("entity_event"),
                                         h.packet("remove_entities"), h.packet("set_entity_data")});
        const auto at = [&](const Bytes& packet) {
            require(std::ranges::count(frames, packet) == 1, "one packet for each victim or projectile");
            return std::ranges::find(frames, packet) - frames.begin();
        };
        const auto event = at(h.wire.level_event(2007, {2, 0, 0}, -5675670));
        const auto removal = at(h.wire.remove_entities({ids[3]}));
        for (auto victim : {ids[1], ids[2]}) {
            server::Wire::PlayerData dying{};
            dying.pose = 7;
            dying.health = 0;
            const auto hit = at(h.wire.damage_event(victim, 23, self, ids[3]));
            const auto death = at(h.wire.entity_event(victim, 3));
            require(hit < death && death < event && event < removal && removal < at(h.wire.player_data(victim, dying)),
                    "each death precedes the splash and late metadata does not add an arrow");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

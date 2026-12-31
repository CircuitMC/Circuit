// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/protocol/sound_tables.hpp"
#include "../../src/server/egg_data.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/view/spawner.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr BlockPos site{0, 0, 2};
constexpr protocol::WirePosition target{site.x, site.y, site.z};

struct Eggs : Host {
    net::ConnId peer{};
    std::size_t offset{};
    int seq{}, owner{};
    const std::vector<int> kinds{packet("add_entity"), packet("sound"), packet("animate"),
                                  packet("container_set_slot"), packet("container_set_content"),
                                  packet("cooldown"), packet("block_changed_ack")};

    explicit Eggs(const char* version, std::uint8_t mode = 0, bool commands = false,
                  std::shared_ptr<const server::ServerData> data = {})
        : Host(version, portal_rules, nullptr, mode, commands, std::move(data), false, 2, false, engine_under_test()) {
        join();
        const auto observer = network.connect(bundle.protocol);
        peer = observer->id();
        network.admit({observer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(peer, play("accept_teleportation").varint(1).take());
        tick({SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}});
        selected({});
        const auto players = selected(peer, offset, {packet("add_entity")});
        require(players.size() == 1, "observer tracks the egg user");
        owner = protocol::open_packet(players.front())->fields.varint().value();
    }
    void tick(std::vector<CommandBody> extra = {}) {
        sessions.process(network, out, *engine, {}, view::Sessions::Clock::time_point{});
        for (auto& body : extra) queue.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }
    void drain() {
        selected({});
        selected(peer, offset, {});
    }
    void direct() { input(play("use_item").varint(0).varint(++seq).f32(0).f32(21).take()); }
    void click(bool off = false, protocol::WirePosition at = target) {
        input(play("use_item_on").varint(off).position(at).varint(1).f32(.5f).f32(1).f32(.5f)
              .boolean(false).boolean(false).varint(++seq).take());
    }
    void touch(int number, int hand) {
        input(play("interact").varint(number).varint(0).varint(hand).boolean(false).take());
    }
    ItemStack timed() const {
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        const auto type = codec->type_id("use_cooldown").value();
        auto bytes = protocol::Writer{}.f32(1.25f).boolean(true).string("x:spawn").take();
        return {items::cow_spawn_egg, 3, 0, ComponentPatch::make(bundle.protocol, {{type, std::move(bytes)}}, {}, {})};
    }
    void born(const Bytes& add, bool baby, double y) const {
        const auto packet = protocol::open_packet(add).value();
        require(packet.id == this->packet("add_entity"), "entity precedes feedback");
        auto fields = packet.fields;
        (void)fields.varint().value();
        (void)fields.uuid().value();
        (void)fields.varint().value();
        require(fields.f64().value() == .5 && fields.f64().value() == y && fields.f64().value() == 2.5 &&
                fields.i8().value() == 0, "exact placement and level pitch");
        const auto yaw = fields.i8().value(), head = fields.i8().value();
        require(baby ? !yaw && head >= 0 && head <= 4 : head == yaw, "initial body and head angles");
    }
    void heard(const Bytes& frame, int height) const {
        auto s = protocol::open_packet(frame)->fields;
        require(s.varint().value() == (bundle.protocol == 769 ? 368 : 370) && s.varint().value() == 6 &&
                s.i32().value() == 4 && s.i32().value() == height * 8 && s.i32().value() == 20 &&
                s.f32().value() == .4f, "adult ambient sound at the exact birth location");
        const auto pitch = s.f32().value();
        require(pitch >= .8f && pitch <= 1.2f && s.remaining() == 8, "adult pitch and seed");
    }
    std::vector<Bytes> frames() { return selected(kinds); }
    std::vector<Bytes> witness() { return selected(peer, offset, kinds); }
};

CIRCUIT_TEST("spawn egg on a block plays one call for both observers before its slot and acknowledgement") {
    for (auto version : releases) {
        Eggs h(version);
        h.tick({place(site, blocks::stone()), SetPlayerSlot{player, 36, h.timed()}});
        h.drain();
        h.click();
        h.tick();
        const auto self = h.frames(), other = h.witness();
        require(self.size() == 4 && other.size() == 2 && self[0] == other[0] && self[1] == other[1] &&
                protocol::open_packet(self[2])->id == h.packet("container_set_slot") &&
                self[3] == h.wire.block_changed_ack(1), "ordered block spawn, no item use cooldown");
        h.born(self[0], false, 1);
        h.heard(self[1], 1);
        auto rest = h.timed();
        rest.count = 2;
        require(h.engine->player(player)->slots[36] == rest, "remaining eggs retain the component");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.frames().empty() && h.witness().empty(), "no duplicate appearance or call");
    }
}

CIRCUIT_TEST("spawn egg on a water source calls before cooldown and debits the hand once per accepted use") {
    for (auto version : releases) {
        Eggs h(version);
        h.tick({place(site, blocks::water_source()), SetPlayerSlot{player, 36, h.timed()}});
        h.drain();
        h.direct();
        h.direct();
        h.tick();
        const auto self = h.frames(), other = h.witness();
        require(self.size() == 5 && other.size() == 2 && self[0] == other[0] && self[1] == other[1] &&
                self[2] == h.wire.cooldown("x:spawn", 25) &&
                protocol::open_packet(self[3])->id == h.packet("container_set_content") &&
                self[4] == h.wire.block_changed_ack(2), "fluid use publishes a menu and blocks the next use");
        h.born(self[0], false, 0);
        h.heard(self[1], 0);
        require(h.engine->player(player)->slots[36].count == 2 &&
                h.engine->block(level, site) == blocks::water_source(), "one debit and no fluid change");
        h.click();
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.wire.block_changed_ack(3)} && h.witness().empty() &&
                h.engine->player(player)->slots[36].count == 2, "cooling hand cannot act through a face");
    }
}

CIRCUIT_TEST("spawn egg on a parent sends the child's bundle and matching hand swing to both players") {
    for (auto version : releases) {
        Eggs h(version);
        SpawnAnimal sheep{AnimalSpecies::sheep, {.5, 0, 2.5}};
        sheep.wool_color = 14;
        h.tick({sheep, SetPlayerSlot{player, 36, {items::cow_spawn_egg, 1}},
                SetPlayerSlot{player, 45, {items::sheep_spawn_egg, 3}}});
        const auto parent = h.selected({h.packet("add_entity")});
        require(parent.size() == 1, "one parent");
        const auto number = protocol::open_packet(parent.front())->fields.varint().value();
        h.drain();
        h.touch(number, 0);
        h.tick();
        require(h.frames().empty() && h.witness().empty() && h.engine->player(player)->slots[36].count == 1,
                "a mismatched egg leaves both players alone");
        h.touch(number, 1);
        h.tick();
        const auto self = h.frames(), other = h.witness();
        require(self.size() == 3 && other.size() == 2 && self[0] == other[0] && self[1] == other[1] &&
                self[1] == h.wire.animate(h.owner, 3) && protocol::open_packet(self[2])->id == h.packet("container_set_slot"),
                "the offhand swing is authoritative and replaces an adult call");
        h.born(self[0], true, 0);
        require(h.engine->player(player)->slots[45].count == 2 &&
                h.engine->entity(level, {2})->animal().wool_color == 14, "one same-color lamb");
        h.tick({SetPlayerSlot{player, 36, {items::sheep_spawn_egg, 1}}, PlayerMode{player, 1}});
        h.drain();
        h.touch(number, 0);
        h.tick();
        const auto free = h.frames();
        require(free.size() == 2 && h.witness() == free && free[1] == h.wire.animate(h.owner, 0) &&
                h.engine->player(player)->slots[36].count == 1, "creative main hand also swings");
    }
}

CIRCUIT_TEST("spawn egg sends a real cage profile to both viewers even after an unchanged species selection") {
    for (auto version : releases) {
        Eggs h(version);
        const PassiveSpawner cage{AnimalSpecies::pig, 1273, 256, 720, 5, 7, 12, 3};
        h.tick({SetBlock{site, registry_block("spawner").raw(), {}, true, cage},
                SetPlayerSlot{player, 45, {items::chicken_spawn_egg, 3}}});
        h.drain();
        const std::vector<int> public_changes{h.packet("add_entity"), h.packet("sound"),
                                              h.packet("block_entity_data"), h.packet("block_event")};
        for (int repeat = 0; repeat != 2; ++repeat) {
            h.click(true);
            h.tick();
            auto after = cage;
            after.species = AnimalSpecies::chicken;
            after.delay -= 2 + repeat;
            const std::vector<Bytes> expected{h.wire.block_entity_data(target, 9, view::spawner_data(after))};
            require(h.selected(public_changes) == expected && h.selected(h.peer, h.offset, public_changes) == expected &&
                    h.engine->player(player)->slots[45].count == 2 - repeat, "one tile update with the running timer");
        }
    }
}

CIRCUIT_TEST("spawn egg calls and family appearances stay in the current dimension at overlapping coordinates") {
    for (auto version : releases) {
        for (auto away : {DimensionId::the_nether, DimensionId::the_end}) {
            Eggs h(version, 0, true);
            h.command(away == DimensionId::the_end ? "execute in the_end run tp @s 0.5 1 0.5 0 0" :
                                                     "execute in the_nether run tp @s 0.5 1 0.5 0 0");
            h.tick();
            require(h.sessions.find(h.id)->dimension == away && h.sessions.find(h.peer)->dimension == level,
                    "the observer stays in the Overworld");
            h.confirm(2);
            h.queue.admit(place({0, 0, 0}, blocks::stone()), away).value();
            h.queue.admit(place({0, 1, 2}, blocks::stone()), away).value();
            h.queue.admit(SetPlayerSlot{player, 36, {items::cow_spawn_egg, 2}}, away).value();
            h.tick();
            h.drain();
            h.click(false, {0, 1, 2});
            h.tick();
            const auto adult = h.frames();
            require(adult.size() == 4 && h.witness().empty() && adult.back() == h.wire.block_changed_ack(1),
                    "one call for the user, no foreign appearance or sound");
            h.born(adult[0], false, 2);
            h.heard(adult[1], 2);
            const auto id = protocol::open_packet(adult[0])->fields.varint().value();
            h.touch(id, 0);
            h.tick();
            const auto calf = h.frames();
            require(calf.size() == 3 && h.witness().empty() && calf[1] == h.wire.animate(h.owner, 0) &&
                    h.engine->player(player)->slots[36].empty(), "private swing and final debit");
            h.born(calf[0], true, 2);
            const auto local = away == DimensionId::the_nether ? AnimalVariant::warm : AnimalVariant::cold;
            const auto expected = h.bundle.protocol == 772 ? local : AnimalVariant::temperate;
            require(h.engine->entity(away, {1}).value().animal().variant == expected &&
                    h.engine->entity(away, {2}).value().animal().variant == expected &&
                    !h.engine->entity(level, {1}) && !h.engine->entity(level, {2}), "two matching local bodies");
        }
    }
}

CIRCUIT_TEST("animal names send only the final label to both viewers before debiting both hands") {
    for (auto version : releases) {
        Eggs h(version);
        const auto first = named(items::name_tag, 1, "First", 0, h.bundle.protocol);
        const auto last = named(items::name_tag, 2, "Last", 0, h.bundle.protocol);
        h.tick({SpawnAnimal{AnimalSpecies::cow, {.5, 0, 2.5}},
                SetPlayerSlot{player, 36, first}, SetPlayerSlot{player, 45, last}});
        const auto parent = h.selected({h.packet("add_entity")});
        require(parent.size() == 1, "one tracked cow");
        const auto number = protocol::open_packet(parent.front())->fields.varint().value();
        const std::vector kinds{h.packet("set_entity_data"), h.packet("sound"), h.packet("animate"),
                                h.packet("container_set_slot"), h.packet("cooldown")};
        h.drain();
        h.touch(number, 0);
        h.touch(number, 1);
        h.tick();
        const auto self = h.selected(kinds), peer = h.selected(h.peer, h.offset, kinds);
        const auto change = h.wire.player_data(number, {}, &last.components);
        require(self.size() == 3 && self.front() == change && peer == std::vector<Bytes>{change} &&
                protocol::open_packet(self[1])->id == h.packet("container_set_slot") &&
                protocol::open_packet(self[2])->id == h.packet("container_set_slot"), "one name, two hand debits");
        const auto body = h.engine->entity(level, {1}).value();
        require(body.animal_name() == last.components && body.animal_display().persistent &&
                !h.engine->player(player)->slots[36].count && h.engine->player(player)->slots[45].count == 1,
                "the second hand wins and naming keeps the cow");
        h.touch(number, 1);
        h.tick();
        const auto repeat = h.selected(kinds);
        require(repeat.size() == 1 && protocol::open_packet(repeat.front())->id == h.packet("container_set_slot") &&
                h.selected(h.peer, h.offset, kinds).empty() && !h.engine->player(player)->slots[45].count,
                "an unchanged name costs one tag without another update");
        h.tick({SetPlayerSlot{player, 36, first}, PlayerMode{player, 1}});
        h.drain();
        h.touch(number, 0);
        h.tick();
        const std::vector<Bytes> renamed{h.wire.player_data(number, {}, &first.components)};
        require(h.selected(kinds) == renamed && h.selected(h.peer, h.offset, kinds) == renamed &&
                h.engine->player(player)->slots[36] == first, "creative renames without spending a tag");
    }
}

CIRCUIT_TEST("animal names on a child egg arrive at the release's own point around the hand swing") {
    for (auto version : releases) {
        Eggs h(version);
        const auto egg = named(items::cow_spawn_egg, 1, "Calf", 0, h.bundle.protocol);
        h.tick({SpawnAnimal{AnimalSpecies::cow, {.5, 0, 2.5}}, SetPlayerSlot{player, 45, egg}});
        const auto parent = h.selected({h.packet("add_entity")});
        require(parent.size() == 1, "one tracked parent");
        const auto number = protocol::open_packet(parent.front())->fields.varint().value();
        h.drain();
        h.touch(number, 1);
        h.tick();
        const std::vector kinds{h.packet("add_entity"), h.packet("set_entity_data"), h.packet("animate"),
                                h.packet("sound"), h.packet("container_set_slot")};
        const auto self = h.selected(kinds), peer = h.selected(h.peer, h.offset, kinds);
        require(self.size() == 5 && peer.size() == 4 && std::equal(peer.begin(), peer.end(), self.begin()) &&
                protocol::open_packet(self.back())->id == h.packet("container_set_slot"),
                "the child bundle and swing precede the hand change");
        h.born(self.front(), true, 0);
        const auto child = protocol::open_packet(self.front())->fields.varint().value();
        const auto fields = [&](bool label) {
            protocol::Writer w;
            w.varint(h.packet("set_entity_data")).varint(child);
            if (label) h.wire.write_name(w, &egg.components, {});
            return w.u8(9).varint(3).f32(10).u8(16).varint(8).boolean(true).u8(0xff).take();
        };
        require(self[1] == fields(h.bundle.protocol == 772) && self[2] == h.wire.animate(h.owner, 3) &&
                self[3] == fields(true), "769 first includes the name after the swing, 772 includes it twice");
        const auto calf = h.engine->entity(level, {2}).value();
        require(calf.animal_name() == egg.components && !calf.animal_display().persistent, "the egg labels the calf");
    }
}

CIRCUIT_TEST("animal names on an endermite egg arrive at birth and a later tag replaces the label") {
    for (auto version : releases) {
        Eggs h(version);
        const auto egg = named(items::endermite_spawn_egg, 1, "Base", 0, h.bundle.protocol);
        const auto tag = named(items::name_tag, 1, "After", 0, h.bundle.protocol);
        h.tick({SetDifficulty{2}, place(site, blocks::stone()), SetPlayerSlot{player, 36, egg},
                SetPlayerSlot{player, 45, tag}});
        h.drain();
        h.click();
        h.tick();
        const std::vector kinds{h.packet("add_entity"), h.packet("set_entity_data"), h.packet("animate"),
                                h.packet("sound"), h.packet("container_set_slot")};
        const auto self = h.selected(kinds), peer = h.selected(h.peer, h.offset, kinds);
        require(self.size() == 5 && peer.size() == 4 && std::equal(peer.begin(), peer.end(), self.begin()) &&
                protocol::open_packet(self.back())->id == h.packet("container_set_slot"),
                "both viewers receive the named mite and its call");
        const auto number = protocol::open_packet(self.front())->fields.varint().value();
        server::Wire::PlayerData data{};
        data.health = 8;
        const auto initial = h.wire.player_data(number, data, &egg.components);
        require(self[1] == initial && protocol::open_packet(self[2])->id == h.packet("sound") &&
                self[3] == initial && !h.engine->entity(level, {1})->animal_display().persistent,
                "the label arrives twice with health");
        h.touch(number, 1);
        h.tick();
        const auto change = h.wire.player_data(number, {}, &tag.components);
        const auto after = h.selected(kinds);
        require(after.size() == 2 && after.front() == change && h.selected(h.peer, h.offset, kinds) ==
                std::vector<Bytes>{change} && protocol::open_packet(after.back())->id == h.packet("container_set_slot") &&
                h.engine->entity(level, {1})->animal_display().persistent, "a tag makes the named mite persistent");
    }
}

std::shared_ptr<server::ServerData> egg_server(const char* version) {
    const auto protocol = BundleRegistry::select_for_replay(version, portal_rules).value()->protocol;
    auto data = std::make_shared<server::ServerData>();
    auto game = std::make_shared<GameData>();
    const auto* codec = protocol::ComponentCodec::for_protocol(protocol);
    game->egg_data_of = [codec](const ComponentPatch& patch) { return server::egg_data(*codec, {}, patch); };
    data->registries = *server::synced_registries(protocol);
    data->game = std::move(game);
    return data;
}

ItemStack red_lamb(int protocol, std::string id) {
    using protocol::nbt::Tag;
    auto item = named(items::cow_spawn_egg, 3, "From item", 0, protocol);
    auto tag = Tag::compound();
    tag.set("id", Tag::string(std::move(id)));
    tag.set("Age", Tag::int_(-100));
    tag.set("Color", Tag::byte(14));
    tag.set("CustomName", Tag::string(protocol == 769 ? R"("From data")" : "From data"));
    tag.set("CustomNameVisible", Tag::boolean(true));
    tag.set("NoAI", Tag::boolean(true));
    tag.set("NoGravity", Tag::boolean(true));
    tag.set("PersistenceRequired", Tag::boolean(true));
    const auto field = EggData::component(protocol).value();
    const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
    item.components = ComponentPatch::make(protocol,
        {item.components.added().front(), {field, codec.from_save(field, tag, {}).value()}}, {}, {});
    return item;
}

CIRCUIT_TEST("spawn egg viewers hear the creaking and see a silent giant") {
    using protocol::nbt::Tag;
    for (auto version : releases) for (bool giant : {false, true}) {
        Eggs h(version, 0, false, egg_server(version));
        auto tag = Tag::compound();
        tag.set("id", Tag::string(giant ? "minecraft:giant" : "minecraft:creaking"));
        tag.set("NoAI", Tag::boolean(true));
        const auto field = EggData::component(h.bundle.protocol).value();
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        ItemStack egg{items::creaking_spawn_egg, 2};
        egg.components = ComponentPatch::make(h.bundle.protocol, {{field, codec.from_save(field, tag, {}).value()}}, {}, {});
        h.tick({SetDifficulty{2}, place(site, blocks::stone()), SetPlayerSlot{player, 36, egg}});
        h.drain();
        h.click();
        h.tick();
        const std::vector kinds{h.packet("add_entity"), h.packet("sound")};
        const auto shared = h.selected(kinds);
        require(shared == h.selected(h.peer, h.offset, kinds) && shared.size() == (giant ? 1u : 2u) &&
                protocol::open_packet(shared.front())->id == h.packet("add_entity"), "one appearance and only the creaking calls");
        require(h.engine->entity(level, {1}).value().kind == (giant ? EntityKind::giant : EntityKind::creaking) &&
                h.engine->player(player)->slots[36].count == 1, "egg data selects the body and consumes one egg");
        if (giant) continue;
        auto sound = protocol::open_packet(shared.back()).value();
        const auto names = protocol::detail::sound_table(h.bundle.protocol);
        const auto holder = sound.fields.varint().value();
        require(sound.id == h.packet("sound") && holder > 0 && static_cast<std::size_t>(holder) <= names.size() &&
                names[static_cast<std::size_t>(holder) - 1] == "minecraft:entity.creaking.ambient" &&
                sound.fields.varint().value() == 5, "hostile creaking call");
    }
}

CIRCUIT_TEST("hostile spawn eggs deliver silent glowing names and an offhand zombie child to both viewers") {
    using protocol::nbt::Tag;
    for (auto version : releases) {
        Eggs h(version, 0, false, egg_server(version));
        auto item = named(items::zombie_spawn_egg, 2, "Red Egg", 0, h.bundle.protocol);
        const auto name = item.components;
        auto tag = Tag::compound();
        tag.set("id", Tag::string("minecraft:zombie"));
        for (const auto* key : {"NoAI", "NoGravity", "Silent", "Glowing", "PersistenceRequired",
                                "CustomNameVisible", "Invulnerable"}) tag.set(key, Tag::boolean(true));
        tag.set("IsBaby", Tag::boolean(false));
        tag.set("LeftHanded", Tag::boolean(false));
        tag.set("Health", Tag::float_(1.75f));
        const auto field = EggData::component(h.bundle.protocol).value();
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        item.components = ComponentPatch::make(h.bundle.protocol,
            {name.added().front(), {field, codec.from_save(field, tag, {}).value()}}, {}, {});
        h.tick({SetDifficulty{2}, place(site, blocks::stone()), SetPlayerSlot{player, 45, item}});
        h.drain();
        h.click(true);
        h.tick();
        const std::vector kinds{h.packet("add_entity"), h.packet("set_entity_data"), h.packet("sound"),
                                h.packet("animate"), h.packet("container_set_slot")};
        const auto self = h.selected(kinds), peer = h.selected(h.peer, h.offset, kinds);
        require(self.size() == 4 && peer.size() == 3 && std::equal(peer.begin(), peer.end(), self.begin()) &&
                protocol::open_packet(self.back())->id == h.packet("container_set_slot"),
                "the silent birth and both complete metadata packets precede the slot");
        h.born(self.front(), false, 1);
        const auto parent = protocol::open_packet(self.front())->fields.varint().value();
        protocol::Writer fields;
        fields.varint(h.packet("set_entity_data")).varint(parent).u8(0).varint(0).u8(64);
        h.wire.write_name(fields, &name, true);
        const auto expected = fields.u8(4).varint(8).boolean(true).u8(5).varint(8).boolean(true)
            .u8(9).varint(3).f32(1.75f).u8(15).varint(0).u8(1).u8(0xff).take();
        require(self[1] == expected && self[2] == expected && h.engine->player(player)->slots[45].count == 1,
                "live metadata keys, independent persistence and one debit");
        h.drain();
        h.touch(parent, 1);
        h.tick();
        const auto child = h.frames(), witness = h.witness();
        require(child.size() == 3 && witness.size() == 2 && child[0] == witness[0] && child[1] == witness[1] &&
                child[1] == h.wire.animate(h.owner, 3) && protocol::open_packet(child[2])->id == h.packet("container_set_slot"),
                "the direct interaction carries a child and offhand swing without the adult call");
        h.born(child.front(), true, 1);
        const auto infant = h.engine->entity(level, {2}).value();
        require(infant.zombie().baby && !infant.zombie().no_ai && !infant.zombie().silent &&
                !infant.zombie().invulnerable && infant.animal_name() == name && h.engine->player(player)->slots[45].empty(),
                "the child receives the item name without the placement overrides");
    }
}

CIRCUIT_TEST("spawn egg entity data places a named lamb before the young call and repeats the complete metadata") {
    for (auto version : releases) {
        Eggs h(version, 0, false, egg_server(version));
        const auto egg = red_lamb(h.bundle.protocol, "sheep");
        h.tick({place(site, blocks::stone()), SetPlayerSlot{player, 45, egg}});
        h.drain();
        h.click(true);
        h.tick();
        const std::vector kinds{h.packet("add_entity"), h.packet("set_entity_data"), h.packet("sound"),
                                h.packet("animate"), h.packet("container_set_slot")};
        const auto self = h.selected(kinds), peer = h.selected(h.peer, h.offset, kinds);
        require(self.size() == 5 && peer.size() == 4 && std::equal(peer.begin(), peer.end(), self.begin()) &&
                protocol::open_packet(self[0])->id == h.packet("add_entity") &&
                protocol::open_packet(self[2])->id == h.packet("sound") &&
                protocol::open_packet(self[4])->id == h.packet("container_set_slot"), "one call and offhand debit");
        const auto number = protocol::open_packet(self.front())->fields.varint().value();
        const auto name = named(egg.item, 1, "From data", 0, h.bundle.protocol).components;
        protocol::Writer fields;
        fields.varint(h.packet("set_entity_data")).varint(number);
        h.wire.write_name(fields, &name, true);
        const auto expected = fields.u8(5).varint(8).boolean(true).u8(9).varint(3).f32(8)
            .u8(15).varint(0).u8(1).u8(16).varint(8).boolean(true).u8(17).varint(0).u8(14).u8(0xff).take();
        require(self[1] == expected && self[3] == expected, "both releases include the full label at placement");
        auto sound = protocol::open_packet(self[2])->fields;
        (void)sound.varint().value();
        require(sound.varint().value() == 6 && sound.i32().value() == 4 && sound.i32().value() == 8 &&
                sound.i32().value() == 20, "neutral call at the lamb");
        (void)sound.f32().value();
        const auto pitch = sound.f32().value();
        const auto body = h.engine->entity(level, {1}).value();
        require(pitch >= 1.3f && pitch <= 1.7f && body.kind == EntityKind::sheep &&
                body.animal_name() == name && body.animal_traits().persistent &&
                h.engine->player(player)->slots[45].count == 2, "the lamb's voice and the embedded name");
    }
}

CIRCUIT_TEST("spawn egg entity data resolves the source receipt and refuses unsupported fields without a debit") {
    for (auto version : releases) {
        Eggs h(version, 0, false, egg_server(version));
        const auto egg = red_lamb(h.bundle.protocol, "minecraft:sheep");
        h.tick({place(site, blocks::water_source()), SetPlayerSlot{player, 36, egg}});
        h.drain();
        h.direct();
        h.tick();
        const auto self = h.frames(), other = h.witness();
        require(self.size() == 4 && other.size() == 2 && self[0] == other[0] && self[1] == other[1] &&
                protocol::open_packet(self[2])->id == h.packet("container_set_content") &&
                self[3] == h.wire.block_changed_ack(1) && h.engine->entity(level, {1})->kind == EntityKind::sheep &&
                h.engine->player(player)->slots[36].count == 2, "the hand receipt follows the actual species");
        const auto invalid = red_lamb(h.bundle.protocol, "minecraft:pig");
        h.tick({SetPlayerSlot{player, 36, invalid}});
        h.drain();
        h.direct();
        h.tick();
        require(h.witness().empty() && !h.engine->entity(level, {2}) &&
                h.engine->player(player)->slots[36] == invalid, "a pig cannot receive a wool color");
    }
}
} // namespace
} // namespace circuit::test::avatar

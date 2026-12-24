// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <bit>

namespace circuit::test::avatar {
namespace {
void strike(Host& h, std::int32_t number) {
    h.input(h.play("interact").varint(number).varint(1).boolean(false).take());
}

int visible_animal(Host& h, SpawnAnimal spawn_animal) {
    h.tick({spawn_animal});
    const auto bodies = h.selected({h.packet("add_entity")});
    require(bodies.size() == 1, "one visible animal");
    return protocol::open_packet(bodies.front()).value().fields.varint().value();
}

// These cases inspect admission, not simulation. Build the published
// frames once and let each selected engine read the same stable snapshot.
void read_snapshot(Host& h) {
    runtime::EngineOptions options;
    options.overworld_floor_y = -1;
    const auto world = h.engine->dump();
    h.engine = restore_engine(h.bundle, 7, world, options);
}

CIRCUIT_TEST("animal melee resolves a live number once per attack and defers an experience query") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        const SpawnAnimal cow{AnimalSpecies::cow, {0.5, 0, 2.5}, 0, 0, {}, true};
        const auto old = visible_animal(h, cow);
        h.tick({RemoveEntity{{1}}});
        const auto number = visible_animal(h, cow);
        require(old != number, "the replacement has a new visible number");
        read_snapshot(h);
        const auto first = h.queue.next_admission();
        strike(h, old);
        strike(h, number);
        strike(h, number);
        h.command("experience query @s points");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto commands = h.queue.drain();
        require(commands.size() == 2 && commands.front().admission == first, "no stale target or speculative command");
        const auto& initial = contracts::get<PlayerAttackAnimal>(commands.front().body);
        require(initial == PlayerAttackAnimal{player, {2}, initial.charge_ticks, false} && initial.charge_ticks > 0 &&
                commands.back() == Command{first + 1, PlayerAttackAnimal{player, {2}, 0, false}},
                "an immediate repeat uses zero charge and the same persistent target");
        require(h.selected({h.packet("system_chat"), h.packet("damage_event"), h.packet("block_changed_ack")}) ==
                std::vector<Bytes>{h.wire.system_chat(protocol::nbt::colored_text("Wait for the current experience update.", "red"))},
                "no pre-commit hurt, block receipt or stale experience");
    }
}

CIRCUIT_TEST("animal melee leaves older rules historical cameras and spectator controls intact") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        for (int path : {0, 1, 2, 3, 4}) {
            const auto camera = path == 1 ? view::ChunkProjection::first_generation : view::ChunkProjection::current;
            const std::uint8_t mode = path == 2 ? 3 : path == 3 ? 1 : path == 4 ? 2 : 0;
            Host h(version, path == 0 ? player_rules : portal_rules, nullptr, mode, false, {}, false, 2, false,
                   runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(), camera);
            h.join();
            h.tick();
            const auto number = visible_animal(h, {AnimalSpecies::sheep, {0.5, 0, 2.5}});
            read_snapshot(h);
            strike(h, number);
            h.sessions.process(h.network, h.out, *h.engine);
            const auto commands = h.queue.drain();
            const auto hits = std::ranges::count_if(commands, [](const auto& cmd) {
                return contracts::holds_alternative<PlayerAttackAnimal>(cmd.body);
            });
            require(hits == (path >= 3), "only active v15 creative and adventure paths admit a new strike here");
        }
    }
}
struct StrikeHost : Host {
    net::ConnId bob{};
    std::size_t offset{};
    int attacker{};

    explicit StrikeHost(const char* version)
        : Host(version, portal_rules) {
        join();
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        tick();
        selected({});
        const auto players = selected(bob, offset, {packet("add_entity")});
        require(players.size() == 1, "the observer tracks the attacker");
        attacker = protocol::open_packet(players.front())->fields.varint().value();
    }
    std::vector<int> prepare(std::vector<CommandBody> setup) {
        tick(std::move(setup));
        const auto adds = selected({packet("add_entity")});
        require(!adds.empty() && adds == selected(bob, offset, {packet("add_entity")}), "same initial animals");
        std::vector<int> numbers;
        for (const auto& add : adds)
            numbers.push_back(protocol::open_packet(add)->fields.varint().value());
        return numbers;
    }
    std::vector<Bytes> observe(bool self) {
        const std::vector<int> kinds{packet("damage_event"), packet("sound"), packet("set_entity_data"),
                                     packet("set_entity_motion"), packet("level_particles"), packet("add_entity"),
                                     packet("entity_event"), packet("animate"), packet("container_set_slot"),
                                     packet("remove_entities"), packet("block_changed_ack")};
        return self ? selected(kinds) : selected(bob, offset, kinds);
    }
    Bytes damage(int number) const {
        const auto& entries = *server::synced_registries(bundle.protocol);
        const auto key = server::registry_index(entries, "minecraft:damage_type", "minecraft:player_attack").value();
        return wire.damage_event(number, key, attacker, attacker);
    }
    Bytes health(int number, float value) const {
        server::Wire::PlayerData data{};
        data.health = value;
        if (!value) data.pose = 7;
        return wire.player_data(number, data);
    }
    static auto index(const std::vector<Bytes>& frames, const Bytes& expected) {
        require(std::ranges::count(frames, expected) == 1, "one matching melee frame");
        return std::ranges::find(frames, expected) - frames.begin();
    }
};

CIRCUIT_TEST("animal melee delivers one direct hit to both viewers without showing an embedded arrow") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        StrikeHost h(version);
        const auto cow = h.prepare({SpawnAnimal{AnimalSpecies::cow, {0.5, 0., 2.5}, 0, 600}}).front();
        for (int tick = 0; tick < 5; ++tick) h.tick();
        h.observe(true);
        h.observe(false);
        strike(h, cow);
        h.input(h.play("swing").varint(0).take());
        h.tick();
        const auto animal = h.engine->entity(level, {1}).value();
        require(animal.animal().injury.damage == 1 && !animal.animal().timers.in_love, "one fully charged punch");
        for (bool self : {true, false}) {
            const auto frames = h.observe(self);
            const auto damage = h.index(frames, h.damage(cow));
            const auto health = h.index(frames, h.health(cow, 9));
            const auto motion = h.wire.entity_motion(cow, Vec3{0, 0, .4});
            require(damage < health && health > 0 && health + 1 < static_cast<int>(frames.size()) &&
                    frames[health - 1] == motion && frames[health + 1] == motion, "the impulse surrounds health");
            if (!self)
                require(h.index(frames, h.wire.animate(h.attacker, 0)) < health, "one witnessed arm animation");
            for (const auto& body : frames) {
                const auto type = protocol::open_packet(body)->id;
                require(type != h.packet("block_changed_ack"), "melee carries no block sequence");
            }
        }
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.observe(true).empty() && h.observe(false).empty(), "a repeated flush has no attack");
    }
}

std::ptrdiff_t melee_sound(const std::vector<Bytes>& frames, Bytes expected, bool variable_pitch = false) {
    // Pitch varies per animal sound. All observers of the actual action
    // must still see the same pitch and seed.
    expected.resize(expected.size() - (variable_pitch ? 12 : 8));
    const auto match = [&](const Bytes& body) { return body.size() >= expected.size() && std::ranges::equal(expected, std::span{body}.first(expected.size())); };
    require(std::ranges::count_if(frames, match) == 1, "one matching melee sound");
    return std::ranges::find_if(frames, match) - frames.begin();
}

void warm_up(StrikeHost& h) {
    h.input(h.play("move_player_pos_rot").f64(.5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
    for (int t = 0; t < 25; ++t) h.tick();
    h.observe(true);
    h.observe(false);
}

CIRCUIT_TEST("animal melee publishes drops before death and a broken weapon between the swing and damage particles") {
    using Sound = server::Wire::PlayerSound;
    using Particle = server::Wire::Particle;
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        StrikeHost h(version);
        ItemStack sword{items::by_name("minecraft:wooden_sword").value(), 1};
        sword.damage = static_cast<std::uint16_t>(items::max_damage(sword) - 1);
        const auto chicken = h.prepare({SetPlayerSlot{player, 36, sword},
                                      SpawnAnimal{AnimalSpecies::chicken, {0.5, 0., 2.5}, 0, 0, 6800}}).front();
        warm_up(h);
        strike(h, chicken);
        h.input(h.play("swing").varint(0).take());
        h.tick();
        require(h.engine->player(player)->slots[36].empty(), "one final use");
        const auto self = h.observe(true), observer = h.observe(false);
        for (const auto* stream : {&self, &observer}) {
            const auto& frames = *stream;
            const auto damage = h.index(frames, h.damage(chicken));
            const auto pain = melee_sound(frames, h.wire.animal_hurt_sound(AnimalSpecies::chicken, true, 4, 0, 20, 1, 0), true);
            const auto death = h.index(frames, h.wire.entity_event(chicken, 3));
            const auto sound = melee_sound(frames, h.wire.player_sound(Sound::attack_sweep, spawn, 1, 1, 0));
            const auto sweep = h.index(frames, h.wire.particles(Particle::sweep_attack,
                                       {.5, 1.8F * .5, 1.5}, {-0., 0, 1}, 0, 0));
            const auto broken = h.index(frames, h.wire.entity_event(h.attacker, 47));
            const auto indicator = h.index(frames, h.wire.particles(Particle::damage_indicator,
                                           {.5, .7F * .5, 2.5}, {.1, 0, .1}, .2F, 2));
            const auto metadata = h.index(frames, h.health(chicken, 0));
            require(damage < pain && pain < death && death < sound && sound < sweep &&
                    sweep < broken && broken < indicator && indicator < metadata,
                    "health and damage indicators follow this target's drops, death and tool break");
            unsigned births{};
            for (auto it = frames.begin(); it != frames.end(); ++it) {
                if (protocol::open_packet(*it)->id != h.packet("add_entity")) continue;
                require(it > frames.begin() + pain && it < frames.begin() + death, "one victim's loot precedes its death");
                ++births;
            }
            require(births != 0, "an adult drops loot");
            if (stream == &self)
                require(std::ranges::count_if(frames, [&](const auto& frame) {
                    return protocol::open_packet(frame)->id == h.packet("container_set_slot");
                }) == 1, "one authoritative empty slot");
            else require(h.index(frames, h.wire.animate(h.attacker, 0)) > indicator, "the animation follows the feedback");
        }
    }
}

CIRCUIT_TEST("animal melee delivers secondary damage before one sweep and uses each version's pre-turn impulse") {
    using Sound = server::Wire::PlayerSound;
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        StrikeHost h(version);
        const ItemStack sword{items::by_name("minecraft:iron_sword").value(), 1};
        const auto numbers = h.prepare({SetPlayerSlot{player, 36, sword},
             SpawnAnimal{AnimalSpecies::cow, {.5, 0., 2.5}}, SpawnAnimal{AnimalSpecies::sheep, {1.7, 0., 2.5}}});
        warm_up(h);
        strike(h, numbers.at(0));
        h.tick();
        require(h.engine->player(player)->slots[36].damage == 1, "two targets wear the sword once");
        for (bool self : {true, false}) {
            const auto frames = h.observe(self);
            const auto first = h.index(frames, h.damage(numbers[0]));
            const auto other = h.index(frames, h.damage(numbers.at(1)));
            const auto sound = melee_sound(frames, h.wire.player_sound(Sound::attack_sweep, spawn, 1, 1, 0));
            const auto primary = h.index(frames, h.health(numbers[0], 4));
            const auto secondary = h.index(frames, h.health(numbers[1], 7));
            require(first < other && other < sound && sound < primary && sound < secondary,
                    "each target is hit before one common sound");
            const auto motion = h.wire.entity_motion(numbers[1], h.bundle.protocol == 769 ?
                Vec3{1646.5 / 8000., 0., 4343.5 / 8000.} : Vec3{823.5 / 8000., 0., 4571.5 / 8000.});
            require(frames.at(secondary - 1) == motion && frames.at(secondary + 1) == motion,
                    "the sweep uses each observed velocity before drag");
        }
    }
}

CIRCUIT_TEST("animal melee resolves two attackers in admission order and does not attribute a departure to its peer") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        StrikeHost h(version);
        const auto numbers = h.prepare({SpawnAnimal{AnimalSpecies::cow, {.5, 0., 2.5}},
                                        SpawnAnimal{AnimalSpecies::pig, {2.5, 0., .5}}});
        for (int t = 0; t < 5; ++t) h.tick();
        h.observe(true);
        h.observe(false);
        strike(h, numbers.at(0));
        h.network.receive(h.bob, h.play("interact").varint(numbers.at(1)).varint(1).boolean(false).take());
        h.network.leave(h.id);
        h.tick();
        require(!h.sessions.find(h.id), "the first attacker departed");
        const auto frames = h.observe(false);
        const auto& entries = *server::synced_registries(h.bundle.protocol);
        const auto type = server::registry_index(entries, "minecraft:damage_type", "minecraft:player_attack").value();
        const auto abandoned = h.index(frames, h.wire.damage_event(numbers[0], type, -1, -1));
        const auto own = h.index(frames, h.wire.damage_event(numbers[1], type, 2, 2));
        require(abandoned < own && own < h.index(frames, h.health(numbers[1], 9)) &&
                abandoned < h.index(frames, h.health(numbers[0], 9)), "neither victim is retargeted");
        require(std::ranges::count_if(frames, [&](const auto& f) {
            return protocol::open_packet(f)->id == h.packet("sound");
        }) == 3, "both animals and only the remaining attacker make sound");
    }
}

CIRCUIT_TEST("animal melee repeats during protection share one damage notification and one velocity pair") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        StrikeHost h(version);
        const auto cow = h.prepare({SpawnAnimal{AnimalSpecies::cow, {.5, 0., 2.5}}}).front();
        for (int t = 0; t < 5; ++t) h.tick();
        h.observe(true);
        h.observe(false);
        strike(h, cow);
        strike(h, cow);
        h.tick();
        for (bool self : {true, false}) {
            const auto frames = h.observe(self);
            const auto first = h.index(frames, h.damage(cow));
            const auto protected_sound = melee_sound(frames, h.wire.player_sound(
                server::Wire::PlayerSound::attack_nodamage, spawn, 1, 1, 0));
            require(first < protected_sound && protected_sound < h.index(frames, h.health(cow, 9)) &&
                    std::ranges::count(frames, h.wire.entity_motion(cow, {0., 0., .4})) == 2,
                    "an ineffective strike cannot duplicate damage or replace the fresh impulse");
        }
    }
}

CIRCUIT_TEST("animal melee keeps both measured weak attack health values and the attacker's arm sequence") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) for (bool armed : {false, true}) {
        StrikeHost h(version);
        const auto cow = h.prepare({SpawnAnimal{AnimalSpecies::cow, {.5, 0, 2.5}}}).front();
        if (armed) h.tick({SetPlayerSlot{player, 36, {items::iron_sword, 1}}});
        warm_up(h);
        // A swing resets charge before the attack. The final swing, like
        // the first, is visible to the other player but not echoed locally.
        const auto swing = h.play("swing").varint(0).take();
        h.input(swing);
        strike(h, cow);
        h.input(swing);
        h.tick();
        const auto hp = std::bit_cast<float>(armed ? 0x410cad58U : 0x411cac08U);
        require(h.engine->entity(level, {1})->animal_health() == hp, "health keeps the exact result");
        for (bool self : {true, false}) {
            const auto frames = h.observe(self);
            const auto injury = h.index(frames, h.damage(cow));
            const auto attack = melee_sound(frames, h.wire.player_sound(
                server::Wire::PlayerSound::attack_weak, spawn, 1, 1, 0));
            const auto health = h.index(frames, h.health(cow, hp));
            const auto animation = h.wire.animate(h.attacker, 0);
            const auto motion = h.wire.entity_motion(cow, {0, 0, .4});
            require(injury < attack && attack < health && frames.at(health - 1) == motion &&
                    frames.at(health + 1) == motion, "damage and motion enclose the exact health update");
            require(std::ranges::count(frames, animation) == (self ? 0 : 2), "only a witness sees both swings");
            if (!self) require(frames.front() == animation && frames.at(attack + 1) == animation,
                               "one swing before the strike and one after its sound");
            require(std::ranges::none_of(frames, [&](const auto& frame) {
                return protocol::open_packet(frame)->id == h.packet("level_particles");
            }), "no sweep or damage indicators");
        }
    }
}

CIRCUIT_TEST("animal melee separates the controlled victim's first step from the initial impulse") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        StrikeHost h(version);
        const auto cow = h.prepare({SpawnAnimal{AnimalSpecies::cow, {.5, 0., 2.5}, 0, 0, {}, true}}).front();
        for (int t = 0; t < 5; ++t) h.tick();
        h.observe(true);
        h.observe(false);
        read_snapshot(h);
        strike(h, cow);
        h.tick();
        const auto body = h.engine->entity(level, {1}).value();
        require(body.position.z == 2.5 + .4F && body.velocity.z == double(.4F) * .91F && !body.on_ground,
                "a zero walking speed still permits one horizontal impulse");
        const std::vector<int> fields{h.packet("set_entity_motion"), h.packet("set_entity_data"),
                                       h.packet("move_entity_pos"), h.packet("entity_position_sync"),
                                       h.packet("move_entity_pos_rot"), h.packet("animate")};
        const auto both = [&](const std::vector<Bytes>& want) {
            require(h.selected(fields) == want && h.selected(h.bob, h.offset, fields) == want,
                    "both viewers receive the same ordered motion and health");
        };
        const auto impact = h.wire.entity_motion(cow, {0, 0, .4F});
        both({impact, h.health(cow, 9), impact});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        both({});
        // A later swing is independent of the already visible wound.
        h.input(h.play("swing").varint(0).take());
        h.tick();
        const auto step = protocol::Writer().varint(h.packet("move_entity_pos")).varint(cow)
            .i16(0).i16(0).i16(1638).boolean(false).take();
        const auto motion = h.wire.entity_motion(cow, {0, 0, 2912.0 / 8000});
        require(h.selected(fields) == std::vector<Bytes>{motion, step}, "only the first movement is due");
        const auto witness = h.selected(h.bob, h.offset, fields);
        require(std::ranges::count(witness, h.wire.animate(h.attacker, 0)) == 1 &&
                witness.size() == 3 && h.index(witness, motion) < h.index(witness, step),
                "the witness sees one swing and velocity before position");
    }
}
} // namespace
} // namespace circuit::test::avatar

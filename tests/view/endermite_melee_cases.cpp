// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <span>

namespace circuit::test::avatar {
namespace {
WorldDump mite_scene(const char* version, Vec3 at = {.5, 0, 2.1}) {
    Host seed(version, portal_rules);
    seed.tick({ticket(7, {}, 1), SetDifficulty{2}});
    auto state = seed.engine->dump();
    auto& mob = state.level(level).entities.emplace_back(EntityKind::endermite);
    mob.assign_spawn_id({state.next_entity_id++});
    mob.uuid = {99, mob.id.value};
    mob.position = at;
    mob.seeded = true;
    mob.own_random = 412;
    return state;
}

void strike(Host& h, int number) {
    h.input(h.play("interact").varint(number).varint(1).boolean(false).take());
}

CIRCUIT_TEST("endermite melee resolves a visible number and rechecks that the target still lives") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto scene = mite_scene(version);
        Host h(version, portal_rules, &scene);
        h.join();
        h.tick();
        h.tick();
        const auto adds = h.selected({h.packet("add_entity")});
        require(adds.size() == 1, "one tracked endermite");
        const auto number = protocol::open_packet(adds.front()).value().fields.varint().value();
        // Read the published view against the current engine snapshot.
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        auto state = h.engine->dump();
        h.engine = restore_engine(h.bundle, 7, state, options);
        const auto first = h.queue.next_admission();
        strike(h, number + 1);
        strike(h, number);
        strike(h, number);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        auto commands = h.queue.drain();
        require(commands.size() == 2 && commands.front().admission == first, "ignore an unknown number");
        const auto& initial = contracts::get<PlayerAttackAnimal>(commands.front().body);
        require(initial.charge_ticks > 0 && initial == PlayerAttackAnimal{player, {1}, initial.charge_ticks, false} &&
                commands.back() == Command{first + 1, PlayerAttackAnimal{player, {1}, 0, false}},
                "same persistent target and no second charge");
        require(h.selected({h.packet("damage_event"), h.packet("set_entity_motion"), h.packet("sound")}).empty(),
                "no speculative melee feedback");
        // A visible corpse can retain its network number for another twenty turns.
        auto& corpse = state.level(level).entities.front().endermite();
        corpse.health = 0;
        corpse.death_time = 1;
        h.engine = restore_engine(h.bundle, 7, state, options);
        strike(h, number);
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.drain().empty(), "no new strike on a corpse");
    }
}

struct MiteFight : Host {
    net::ConnId bob{};
    std::size_t offset{};
    int number{};

    MiteFight(const char* version, const WorldDump& scene)
        : Host(version, portal_rules, &scene, 0, true, {}, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        tick();
        const std::vector types{packet("add_entity")};
        for (const auto& frames : {selected(types), selected(bob, offset, types)}) {
            int found{};
            for (const auto& frame : frames) {
                auto add = protocol::open_packet(frame).value();
                const auto id = add.fields.varint().value();
                if (add.fields.uuid() == protocol::Uuid{99, 1}) {
                    require(!found && add.fields.varint() == 40, "one visible endermite");
                    found = id;
                }
            }
            require(found && (!number || number == found), "both players see the same target");
            number = found;
        }
    }

    std::vector<Bytes> observe(bool self, const std::vector<int>& types) {
        return self ? selected(types) : selected(bob, offset, types);
    }
};

CIRCUIT_TEST("endermite melee orders hurt, experience, death and contact velocity for both listeners") {
    using enum TraceKind;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool fatal : {false, true}) {
        MiteFight h(version, mite_scene(version));
        const bool modern = h.bundle.protocol == 772;
        const int attacker = h.sessions.find(h.id)->number;
        const auto weapon = items::by_name(fatal ? "minecraft:iron_axe" : "minecraft:wooden_sword").value();
        h.tick({SetPlayerSlot{player, hotbar_first, {weapon, 1}}, SetGameRule{"doMobLoot", 1}});
        for (bool self : {true, false}) h.observe(self, {});
        h.tick({PlayerAttackAnimal{player, {1}, 30}});
        const auto& events = h.engine->events();
        const auto hit = std::ranges::find(events, endermite_hurt, &TraceRecord::kind);
        require(hit != events.end() && events.end() - hit >= 3 && hit[1].kind == animal_strike_sound &&
                hit[2].kind == animal_strike_motion, "one accepted contact");
        const Vec3 at{bits_double(hit[1].a), bits_double(hit[1].b), bits_double(hit[1].c)};
        const Vec3 push{bits_double(hit[2].a), bits_double(hit[2].b), bits_double(hit[2].c)};
        const auto motion = h.wire.entity_motion(h.number, push);
        server::Wire::PlayerData data{};
        data.health = fatal ? 0 : 4;
        if (fatal) data.pose = 7;
        const auto health = h.wire.player_data(h.number, data);
        const auto wound = h.wire.damage_event(h.number, 34, attacker, attacker);
        const auto death = h.wire.entity_event(h.number, 3);
        const auto orb = h.packet(modern ? "add_entity" : "add_experience_orb");
        const std::vector types{h.packet("damage_event"), h.packet("sound"), h.packet("entity_event"),
                                h.packet("set_entity_data"), h.packet("set_entity_motion"), orb,
                                h.packet("bundle_delimiter"), h.packet("level_particles")};
        Bytes shared;
        for (bool self : {true, false}) {
            const auto frames = h.observe(self, types);
            const auto index = [&](const Bytes& bytes) {
                require(std::ranges::count(frames, bytes) == 1, "a single ordered frame");
                return static_cast<std::size_t>(std::ranges::find(frames, bytes) - frames.begin());
            };
            const auto pain = index(wound) + 1;
            const auto& heard = frames.at(pain);
            auto expected = h.wire.endermite_hurt_sound(fatal, static_cast<int>(at.x * 8), static_cast<int>(at.y * 8),
                                                        static_cast<int>(at.z * 8), 1, 0);
            expected.resize(expected.size() - 12);
            require(heard.size() == expected.size() + 12 && std::ranges::equal(expected, std::span{heard}.first(expected.size())) &&
                    (shared.empty() || heard == shared), "same hostile sound, pitch and seed for every listener");
            shared = heard;
            const auto hp = index(health);
            require(hp > pain + 1 && hp + 1 < frames.size() && frames[hp - 1] == motion && frames[hp + 1] == motion &&
                    std::ranges::count(frames, motion) == 2, "contact impulse surrounds health once");
            if (fatal) {
                const auto delimiter = protocol::Writer{}.varint(h.packet("bundle_delimiter")).take();
                require(index(death) == pain + 5 && frames[pain + 1] == delimiter && frames[pain + 4] == delimiter &&
                        hp > pain + 5, "death follows the complete experience bundle");
                auto add = protocol::open_packet(frames[pain + 2]).value();
                const auto id = add.fields.varint().value();
                require(add.id == orb && id != h.number, "a new experience orb");
                if (modern) {
                    require(add.fields.uuid() && add.fields.varint() == 47 && add.fields.f64() == at.x &&
                            add.fields.f64() == at.y && add.fields.f64() == at.z &&
                            frames[pain + 3] == h.wire.orb_metadata(id, 3), "three points at the victim's feet");
                } else {
                    require(frames[pain + 2] == h.wire.experience_orb(id, {}, 0, at, 3) &&
                            protocol::open_packet(frames[pain + 3])->id == h.packet("set_entity_motion"),
                            "legacy orb and launch impulse");
                }
            } else {
                require(!std::ranges::contains(frames, death) && !std::ranges::contains(frames, h.wire.entity_event(h.number, 60)),
                        "surviving target");
            }
            const auto center = Vec3{at.x, at.y + .3F * .5, at.z};
            const auto indicator = h.wire.particles(server::Wire::Particle::damage_indicator, center,
                                                     {.1, 0, .1}, .2F, fatal ? 4 : 2);
            require(index(indicator) < hp, "damage indicators use half the endermite height");
        }
        if (!fatal) continue;
        for (int turn = 1; turn < 20; ++turn) {
            h.tick();
            for (bool self : {true, false}) {
                const auto seen = h.observe(self, {h.packet("entity_event"), h.packet("remove_entities")});
                const auto effect = h.wire.entity_event(h.number, 60);
                const auto retire = h.wire.remove_entities({h.number});
                require(std::ranges::count(seen, effect) == (turn == 19) &&
                        std::ranges::count(seen, retire) == (turn == 19) &&
                        std::ranges::find(seen, effect) <= std::ranges::find(seen, retire),
                        "the twentieth death turn shows particles before removal");
            }
        }
    }
}

CIRCUIT_TEST("endermite attacks distinguish shield contact, player injury and a fatal mob source") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int path : {0, 1, 2}) {
        const bool guarded = path == 1, fatal = path == 2;
        auto scene = mite_scene(version, {.5, 0, 1.3});
        auto& inv = scene.players.emplace_back();
        inv.player = player;
        auto& avatar = inv.avatar.emplace();
        avatar.position = spawn;
        avatar.game_mode = 0;
        avatar.living.health = fatal ? 1 : 20;
        if (guarded) inv.slots[offhand_slot] = {items::shield, 1};
        auto& mob = scene.level(level).entities.front();
        mob.own_random = 0;
        mob.endermite().activity.target = player;
        mob.endermite().activity.attack_delay = 2;
        MiteFight h(version, scene);
        const auto victim = h.sessions.find(h.id)->number;
        std::vector<CommandBody> actions{PlayerMove{player, spawn, 0, 0, true}};
        if (guarded) actions.emplace_back(PlayerShield{player, offhand_slot});
        h.tick(std::move(actions));
        const auto& events = h.engine->events();
        const auto bite = std::ranges::find(events, TraceKind::endermite_attack, &TraceRecord::kind);
        require(bite != events.end() && events.end() - bite >= 3 && bite[1].kind == TraceKind::player_hurt &&
                bite[2].kind == TraceKind::player_impulse, "one linked bite");
        const auto velocity = h.wire.entity_motion(victim, {0, guarded ? .3136 : .275184, guarded ? -.0819 : -.2184});
        const auto animation = h.wire.animate(h.number, 0);
        const auto damage = h.wire.damage_event(victim, 28, h.number, h.number);
        const auto enter = h.wire.combat_enter(), end = h.wire.combat_end(0);
        const auto death = h.wire.entity_event(victim, 3);
        const std::vector types{h.packet("animate"), h.packet("damage_event"), h.packet("hurt_animation"),
                                h.packet("entity_event"), h.packet("player_combat_enter"), h.packet("player_combat_end"),
                                h.packet("player_combat_kill"), h.packet("system_chat"), h.packet("set_health"),
                                h.packet("set_entity_motion"), h.packet("set_entity_data"), h.packet("sound")};
        for (bool self : {true, false}) {
            const auto frames = h.observe(self, types);
            const auto index = [&](const Bytes& frame) {
                return std::ranges::find(frames, frame) - frames.begin();
            };
            const auto present = [&](const Bytes& frame) { return std::ranges::contains(frames, frame); };
            const auto sound = [&](server::Wire::PlayerSound kind) {
                auto expected = h.wire.player_sound(kind, spawn, 1, 1, 0);
                expected.resize(expected.size() - 12);
                return std::ranges::count_if(frames, [&](const Bytes& f) {
                    return f.size() == expected.size() + 12 && std::ranges::equal(expected, std::span{f}.first(expected.size()));
                });
            };
            using Sound = server::Wire::PlayerSound;
            require(std::ranges::count(frames, animation) == 1 && present(enter) == (self && !guarded) &&
                    present(end) == (fatal && self) && sound(fatal ? Sound::death : Sound::hurt) == !self,
                    "one visible attack, private combat clock and watcher sound");
            require(present(damage) == !guarded && std::ranges::count(frames, velocity) == 2 - self - guarded,
                    "a block only moves the victim for observers");
            if (guarded) {
                require(present(h.wire.entity_event(victim, 29)) == (h.bundle.protocol == 769) &&
                        sound(Sound::shield_block) == (h.bundle.protocol == 772), "versioned shield feedback");
                continue;
            }
            server::Wire::PlayerData data{};
            data.health = fatal ? 0 : 18;
            const auto health = h.wire.player_data(victim, data);
            require(index(animation) < index(damage) && index(damage) < index(health) && present(health),
                    "the mob is both the cause and the direct source");
            const auto hurt = h.wire.hurt_animation(victim, 89.99999237060547f);
            require(present(hurt) == self && present(death) == fatal, "private hurt angle and shared death");
            if (self) {
                require(index(enter) < index(damage) && index(damage) < index(hurt) &&
                        index(hurt) < index(health) && index(health) < index(velocity), "victim ordering");
                if (fatal) require(index(death) < index(end) && index(end) < index(health), "combat ends on death");
            } else require(index(velocity) < index(health), "observer sees the first velocity before health");
            if (fatal) {
                const auto includes = [](const Bytes& bytes, std::string_view text) {
                    return std::ranges::search(bytes, std::as_bytes(std::span{text})).begin() != bytes.end();
                };
                const auto count = std::ranges::count_if(frames, [&](const auto& bytes) {
                    return includes(bytes, "death.attack.mob") && includes(bytes, "entity.minecraft.endermite") &&
                           includes(bytes, protocol::Uuid{99, 1}.text()) &&
                           includes(bytes, h.bundle.protocol == 769 ? "hoverEvent" : "hover_event");
                });
                require(count == 1 + self, "the death screen and public message identify this endermite");
            }
        }
    }
}

CIRCUIT_TEST("animal effect profile shows a weakened endermite swing without a player damage packet") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto scene = mite_scene(version, {.5, 0, 1.3});
        auto& inv = scene.players.emplace_back();
        inv.player = player;
        auto& avatar = inv.avatar.emplace();
        avatar.position = spawn;
        avatar.game_mode = 0;
        auto& mob = scene.level(level).entities.front();
        mob.own_random = 0;
        mob.endermite().activity.target = player;
        mob.endermite().activity.attack_delay = 2;
        require(mob.set_splash_effects({{17, {{0, 200}}}}), "Weakness I");
        MiteFight h(version, scene);
        for (bool self : {true, false}) h.observe(self, {});
        h.tick({PlayerMove{player, spawn, 0, 0, true}});
        const auto& events = h.engine->events();
        const auto found = std::ranges::find(events, TraceKind::endermite_attack, &TraceRecord::kind);
        require(found != events.end() && !found->b && !found->c &&
                std::ranges::find(events, TraceKind::player_hurt, &TraceRecord::kind) == events.end(),
                "the swing needs no synthetic victim");
        const std::vector types{h.packet("animate"), h.packet("damage_event"), h.packet("hurt_animation"),
                                h.packet("player_combat_enter"), h.packet("set_health")};
        for (bool self : {true, false}) {
            const auto packets = h.observe(self, types);
            require(packets.size() == 1 && packets.front() == h.wire.animate(h.number, 0), "only the attacker swings for both listeners");
        }
    }
}

CIRCUIT_TEST("animal effect profile announces a resisted melee contact to the player and witness") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto scene = mite_scene(version);
        require(scene.level(level).entities.front().set_splash_effects({{10, {{4, 600}}}}), "complete resistance");
        MiteFight h(version, scene);
        const int attacker = h.sessions.find(h.id)->number;
        const auto weapon = items::by_name("minecraft:wooden_sword").value();
        h.tick({SetPlayerSlot{player, hotbar_first, {weapon, 1}}});
        for (bool self : {true, false}) h.observe(self, {});
        h.tick({PlayerAttackAnimal{player, {1}, 30}});
        const auto& events = h.engine->events();
        const auto hit = std::ranges::find(events, TraceKind::endermite_hurt, &TraceRecord::kind);
        require(hit != events.end() && events.end() - hit >= 3 && hit[2].kind == TraceKind::animal_strike_motion &&
                (hit->c & strike::resisted) && (hit->c & strike::fresh) && (hit->c & strike::hit) &&
                !(hit->c >> 32) && h.engine->dump().level(level).entities.front().endermite().health == 8,
                "a hit with no health loss still imparts motion but never sends damage particles");
        const auto wound = h.wire.damage_event(h.number, 34, attacker, attacker);
        for (bool self : {true, false}) {
            const auto frames = h.observe(self, {h.packet("damage_event"), h.packet("entity_event")});
            require(frames.size() == 1 && frames.front() == wound, "both viewers see the same single damage source");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

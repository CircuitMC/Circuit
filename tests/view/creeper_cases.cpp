// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/projectile_summon.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "../../src/view/creeper_summon.hpp"
#include <circuit/contracts/creeper_event.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <set>

namespace circuit::test::avatar {
namespace {
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

CIRCUIT_TEST("wind charges select copper and wooden openings from their previous state") {
    using namespace gameplay::blocks;
    for (auto version : versions) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        const bool old = h.bundle.protocol == 769;
        const auto check = [&](gameplay::BlockState s, int holder) {
            const TraceRecord cue{{5, Phase::entities, 14, 8}, TraceKind::wind_block, {-1, -60, 2}, 14, s.raw()};
            const auto bytes = h.wire.wind_click(cue, 1);
            auto open = protocol::open_packet(bytes).value();
            auto& r = open.fields;
            require(r.varint() == holder && r.varint() == 4 && r.i32() == -4 && r.i32() == -476 &&
                    r.i32() == 20 && r.f32() == 1.f, "holder, block source and cell center");
            const auto pitch = r.f32().value();
            require(pitch >= .9f && pitch <= 1.f, "opening pitch");
        };
        check(button(ButtonKind::oak), old ? 1607 : 1683);
        check(button(ButtonKind::polished_blackstone), old ? 1404 : 1445);
        for (const auto opened : {false, true}) {
            check(door(DoorKind::copper, Direction::north, false, false, opened), (old ? 355 : 357) - opened);
            check(door(DoorKind::oak, Direction::north, false, false, opened), (old ? 1603 : 1679) - opened);
            check(trapdoor(DoorKind::waxed_exposed_copper, Direction::north, false, opened), (old ? 362 : 364) - opened);
            check(trapdoor(DoorKind::oak, Direction::north, false, opened), (old ? 1605 : 1681) - opened);
            check(fence_gate(DoorKind::oak, Direction::north, opened), (old ? 530 : 542) - opened);
        }
    }
}

CIRCUIT_TEST("creeper summons validate the ordinary fields and the two ignition limits before dispatch") {
    for (auto version : versions) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        const std::array<std::string_view, 3> point{"0.5", "0", "2.5"};
        const auto parse = [&](std::string_view literal) {
            return view::creeper_summon(h.bundle, h.wire, level, spawn, point, literal);
        };
        require(view::creeper_type("creeper") && view::creeper_type("minecraft:creeper") &&
                !view::creeper_type("custom:creeper") && !view::creeper_type("creeper_extra"), "exact summon type");
        require(parse("")->natural && !parse("{}")->natural && parse("{}")->fuse == 30 &&
                parse("{}")->explosion_radius == 3, "explicit and natural spawn requests");
        const auto complete = parse("{Health:9.5f,Fuse:3s,ExplosionRadius:8b,Tags:[\"a\",\"b\",\"a\"],"
                                    "NoAI:1b,NoGravity:1b,LeftHanded:1b,powered:1b,ignited:1b,"
                                    "CustomNameVisible:1b,Glowing:1b,Silent:1b,Invulnerable:1b}");
        require(complete && complete->health == 9.5f && complete->fuse == 3 && complete->explosion_radius == 8 &&
                complete->no_ai && complete->no_gravity && complete->left_handed && complete->powered &&
                complete->ignited && complete->tags == std::vector<std::string>{"a", "b"} && complete->name_visible &&
                complete->glowing && complete->silent && complete->invulnerable, "bounded structured creeper");
        for (const auto bad : {"{Fuse:32768}", "{Fuse:-32769}", "{Fuse:1.5f}", "{powered:2b}", "{ignited:0}",
                               "{ExplosionRadius:9}", "{ExplosionRadius:-1}", "{ExplosionRadius:\"1\"}",
                               "{Health:21f}", "{Unknown:1b}", "{Tags:[3]}", "{FromBucket:1b}", "{NoAI:1b"})
            require(!parse(bad), "unsupported creeper input");
        h.join();
        h.queue.admit(ticket(903, {}, 0), DimensionId::the_nether).value();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        h.command("summon creeper 1 0 4 {ExplosionRadius:9}");
        h.command("summon minecraft:creeper 0.5 0 2.5 {Health:9.5f,NoAI:1b,NoGravity:1b,LeftHanded:1b,"
                  "Silent:1b,Glowing:1b,powered:1b,ignited:1b}");
        h.command("execute in the_nether run summon creeper 2 40 4 {NoAI:1b}");
        h.command("execute in the_nether run summon creeper 2 -140000 4");
        h.tick();
        const auto state = h.engine->dump();
        const auto& here = state.overworld().entities;
        const auto& there = state.level(DimensionId::the_nether).entities;
        require(here.size() == 1 && there.size() == 1 && here.front().kind == EntityKind::creeper &&
                there.front().kind == EntityKind::creeper && there.front().creeper().no_ai, "summon dimension and bounds");
        const int birth = h.packet("add_entity"), meta = h.packet("set_entity_data");
        const auto bodies = h.selected({birth, meta});
        int number{}, count{};
        for (const auto& bytes : bodies) {
            auto packet = protocol::open_packet(bytes).value();
            if (packet.id == birth) {
                require(!number, "one local body");
                number = packet.fields.varint().value();
                (void)packet.fields.uuid().value();
                require(packet.fields.varint() == 30, "creeper type on both versions");
            } else if (number) {
                const auto image = protocol::Writer{}.varint(meta).varint(number).u8(0).varint(0).u8(64)
                    .u8(4).varint(8).boolean(true).u8(5).varint(8).boolean(true).u8(9).varint(3).f32(9.5f)
                    .u8(15).varint(0).u8(3).u8(17).varint(8).boolean(true).u8(18).varint(8).boolean(true).u8(255).take();
                count += bytes == image;
            }
        }
        require(number && count == 2, "the initial health, flags, charge and lit state are repeated once");
    }
}

CIRCUIT_TEST("airborne mob charge uses separate byte and boolean serializers at index 16") {
    for (auto version : versions) {
        Host h(version, portal_rules);
        const bool early = h.bundle.protocol == 769;
        using Voice = server::Wire::HostileVoice;
        for (bool ghast : {false, true}) for (bool active : {false, true}) {
            server::Wire::PlayerData update{};
            (ghast ? update.ghast_charge : update.blaze_charge) = active;
            const auto expected = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(10)
                .u8(16).varint(ghast ? 8 : 0).u8(active ? 1 : 0).u8(255).take();
            require(h.wire.player_data(10, update) == expected, "both charge edges");
            update.warden_anger = 0;
            bool rejected{};
            try { (void)h.wire.player_data(10, update); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "a false charge still occupies the slot");
            const int holder = ghast ? (early ? 611 : 624) : 166;
            const auto sound = protocol::Writer{}.varint(h.packet("sound")).varint(holder - active).varint(5)
                .i32(4).i32(-480).i32(20).f32(ghast ? 5.f : 1.f).f32(1.f).i64(12).take();
            require(h.wire.hostile_hurt_sound(ghast ? Voice::ghast : Voice::blaze, active,
                    4, -480, 20, 1.f, 12) == sound, "hurt and death holders");
        }
    }
}

CIRCUIT_TEST("leash links use fixed-width ids and happy ghast tethers do not represent descent") {
    for (auto version : versions) {
        Host h(version, portal_rules);
        for (auto target : {0, 130, 1000001}) {
            const auto expected = protocol::Writer{}.varint(h.packet("set_entity_link")).i32(132).i32(target).take();
            require(expected == h.wire.entity_link(132, target), "target zero releases a leash");
        }
        if (h.bundle.protocol != 772) continue;
        server::Wire::EquippedData active{};
        active.species = GroundSpecies::happy_ghast;
        active.standing_player = true;
        const auto old = active;
        active.quad_leash = true;
        const auto tether = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(132)
            .u8(17).varint(8).boolean(true).u8(255).take();
        require(h.wire.player_data(132, {}, nullptr, {}, &active, &old) == tether,
                "independent of the standing-player field");
    }
}

CIRCUIT_TEST("creeper feedback separates small blasts from emitters and reserves metadata slots") {
    for (auto version : versions) {
        Host h(version, portal_rules);
        const bool early = h.bundle.protocol == 769;
        for (const bool large : {false, true}) {
            const auto expected = protocol::Writer{}.varint(h.packet("explode")).f64(.5).f64(0).f64(2.5)
                .boolean(true).f64(0).f64(0).f64(0).varint(large ? 21 : 22).varint(early ? 603 : 616).take();
            require(expected == h.wire.explosion({.5, 0, 2.5}, Vec3{}, large), "a zero impulse is present");
        }
        using Cue = server::Wire::CreeperSound;
        for (auto [voice, id] : {std::pair{Cue::prime, early ? 396 : 398}, {Cue::flint, early ? 546 : 559},
                                 {Cue::charge, early ? 531 : 543}}) {
            const float pitch = voice == Cue::prime ? .5f : .9f;
            const auto expected = protocol::Writer{}.varint(h.packet("sound")).varint(id).varint(5)
                .i32(4).i32(-480).i32(20).f32(1).f32(pitch).i64(76).take();
            require(h.wire.creeper_sound(voice, 4, -480, 20, pitch, 76) == expected, "hostile ignition sound");
        }
        server::Wire::PlayerData data{};
        data.swell_direction = -1;
        const auto falling = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(21)
            .u8(16).varint(1).varint(-1).u8(255).take();
        require(h.wire.player_data(21, data) == falling, "direction uses a signed VarInt");
        const auto reject = [&](auto input) {
            try { (void)h.wire.player_data(21, input); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        data.swell_direction = 2;
        require(reject(data), "direction outside -1..1");
        data.swell_direction = 1;
        data.from_bucket = false;
        require(reject(data), "conflicting index 16");
        data.from_bucket.reset();
        data.skin_parts = 0;
        require(reject(data), "player appearance cannot claim creeper metadata");
    }
}

struct Ignition : Host {
    net::ConnId observer;
    std::size_t cursor{};
    int body{}, witness{}, actor{};
    explicit Ignition(const char* version, bool creative = false, bool commands = false)
        : Host(version, portal_rules, nullptr, creative, commands, {}, false, 2, false, engine_under_test()) {
        join();
        auto connection = network.connect(bundle.protocol);
        observer = connection->id();
        network.admit({connection, {protocol::Uuid{4, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(observer, play("accept_teleportation").varint(1).take());
        tick({SetDifficulty{2}, SetGameRule{"doMobLoot", 0}, SetGameRule{"mobGriefing", 0}});
        tick();
        actor = sessions.find(id)->number;
        drain();
    }
    void drain() {
        selected({});
        selected(observer, cursor, {});
    }
    void equip(ItemStack stack, bool other = false, bool silent = false, bool charged = false,
               std::int16_t fuse = 30, float health = 20) {
        tick({SetPlayerSlot{player, other ? offhand_slot : hotbar_first, stack},
              SpawnCreeper{.position = {.5, 0, 2.5}, .health = health, .fuse = fuse,
                           .explosion_radius = 1, .no_ai = true, .no_gravity = true, .persistent = true,
                           .silent = silent, .powered = charged}});
        const int add = packet("add_entity");
        const auto self = selected({add});
        const auto peer = selected(observer, cursor, {add});
        require(self.size() == 1 && peer.size() == 1, "one live creeper per client");
        body = protocol::open_packet(self.front())->fields.varint().value();
        witness = protocol::open_packet(peer.front())->fields.varint().value();
    }
    void ignite(bool other = false) {
        input(play("interact").varint(body).varint(0).varint(other).boolean(false).take());
    }
    std::vector<Bytes> seen(bool peer) {
        return selected(peer ? observer : id, peer ? cursor : read,
                        {packet("sound"), packet("entity_event"), packet("set_entity_data"),
                         packet("container_set_slot"), packet("container_set_content"), packet("add_entity"),
                         packet("explode"), packet("remove_entities"), packet("damage_event"), packet("hurt_animation")});
    }
    void feedback(bool peer, bool charge, bool first, bool broken, bool offhand, bool prime, bool debit) {
        const int target = peer ? witness : body;
        const int sound = packet("sound"), meta = packet("set_entity_data");
        const int tool = charge ? (bundle.protocol == 769 ? 531 : 543) : (bundle.protocol == 769 ? 546 : 559);
        const int hiss = bundle.protocol == 769 ? 396 : 398;
        const auto lit = protocol::Writer{}.varint(meta).varint(target).u8(18).varint(8).boolean(true).u8(255).take();
        const auto active = protocol::Writer{}.varint(meta).varint(target).u8(16).varint(1).varint(1).u8(255).take();
        const auto snap = wire.entity_event(actor, offhand ? 48 : 47);
        std::string order;
        int starts{};
        for (const auto& bytes : seen(peer)) {
            auto event = protocol::open_packet(bytes).value();
            if (event.id == sound) {
                const auto holder = event.fields.varint().value();
                if (holder != tool && holder != hiss) continue;
                require(event.fields.varint() == 5 && event.fields.i32() == 4 && event.fields.i32() == 0 &&
                        event.fields.i32() == 20 && event.fields.f32() == 1.f, "hostile category and origin");
                const auto pitch = event.fields.f32().value();
                if (holder == tool) {
                    require(pitch >= .8f && pitch <= 1.2f, "bounded ignition pitch");
                    order += 's';
                } else {
                    require(pitch == .5f, "initial fuse pitch");
                    ++starts;
                }
            } else if (bytes == snap) order += 'b';
            else if (bytes == lit) order += 'i';
            else if (bytes == active) order += 'd';
            else if (event.id == packet("container_set_slot") || event.id == packet("container_set_content"))
                order += 'h';
        }
        require(starts == int(prime), "prime exactly once on the first creature turn");
        std::string expected = peer ? "s" : "";
        if (broken) expected += 'b';
        if (first) expected += 'i';
        if (!peer && debit) {
            require(std::ranges::count(order, 'h') == 1, "one local hand debit");
            std::erase(order, 'h');
        }
        if (prime) expected += 'd';
        require(order == expected, "observer tool, break, ignition, direction");
    }
};

CIRCUIT_TEST("End crystal viewers keep their own source after removal and through blast delivery") {
    for (auto version : versions) {
        Ignition h(version, false, true);
        h.command("summon minecraft:end_crystal 0.5 0 2.5 {ShowBottom:0b,beam_target:[I;-3,7,1]}");
        h.tick();
        for (bool peer : {false, true}) {
            const auto seen = h.seen(peer);
            const auto birth = std::ranges::find_if(seen, [&](const auto& bytes) {
                return protocol::open_packet(bytes)->id == h.packet("add_entity");
            });
            require(birth != seen.end(), "a visible crystal");
            int& number = peer ? h.witness : h.body;
            number = protocol::open_packet(*birth)->fields.varint().value();
            const auto meta = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(number)
                .u8(8).varint(11).boolean(true).position({-3, 7, 1}).u8(9).varint(8).boolean(false).u8(255).take();
            require(std::ranges::find(seen, meta) != seen.end(), "optional beam and hidden bottom");
        }
        h.input(h.play("interact").varint(h.body).varint(1).boolean(false).take());
        h.tick();
        for (bool peer : {false, true}) {
            const auto bytes = h.seen(peer);
            const auto number = peer ? h.witness : h.body;
            const auto gone = std::ranges::find(bytes, h.wire.remove_entities({number}));
            const auto injury = std::ranges::find(bytes, h.wire.damage_event(h.actor, 35, h.actor, number));
            const auto blast = std::ranges::find_if(bytes, [&](const auto& frame) {
                return protocol::open_packet(frame)->id == h.packet("explode");
            });
            require(gone < injury && injury < blast && blast != bytes.end(),
                    "removal precedes the credited damage packet and the blast");
            require(std::ranges::any_of(blast + 1, bytes.end(), [&](const auto& frame) {
                return protocol::open_packet(frame)->id == h.packet("sound");
            }), "swing feedback follows the blast");
        }
    }
}
CIRCUIT_TEST("creeper ignition repeats only the tool and debit and respects survival and creative offhands") {
    for (const auto version : versions) for (bool creative : {false, true}) {
        Ignition h(version, creative);
        h.equip({items::fire_charge, 3}, creative);
        for (int step = 0; step != 2; ++step) {
            h.ignite(creative);
            h.tick();
            for (bool observer : {false, true})
                h.feedback(observer, true, !step, false, creative, !step, !creative);
            const auto held = h.engine->player(player)->slots[creative ? offhand_slot : hotbar_first];
            require(held.count == (creative ? 3 : 2 - step), "repeated lighting uses one charge each time");
        }
    }
}

CIRCUIT_TEST("creeper frozen ignition verifies the owner and debit and replays neither after thaw") {
    for (const auto version : versions) {
        Ignition h(version);
        h.equip({items::flint_and_steel, 1, 63}, true, true);
        const auto initial = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        auto closed = engine_under_test()(h.bundle, 7, options, &initial);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.ignite(true);
        h.sessions.process(h.network, h.out, *closed);
        const auto commands = h.queue.drain();
        require(commands.size() == 1, "one ignition admission");
        const auto& ignite = contracts::get<PlayerIgniteCreeper>(commands.front().body);
        require(ignite.player == player && ignite.hand == 1 && ignite.target == initial.overworld().entities.front().id,
                "the selected hand is an intent");
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(receipt.events.size() == 4 && receipt.slots.size() == 1 && receipt.slots[0].value.empty() &&
                creeper_event::ignition(receipt.events[1], receipt.events[2]), "one slot changed on break");
        const auto reject = [&](auto edit) {
            auto copy = receipt;
            edit(copy.events);
            bool refused{};
            try { h.sessions.commit_prefix(commands, copy); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "malformed ignition receipt rejected before publication");
        };
        reject([](auto& events) { events[1].c ^= 1; });
        reject([](auto& events) { events[2].b ^= creeper_event::offhand; });
        reject([](auto& events) { events[2].a += 1; });
        reject([](auto& events) { events.pop_back(); });
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        for (bool observer : {false, true})
            h.feedback(observer, false, true, true, true, false, true);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        for (bool observer : {false, true})
            require(h.seen(observer).empty(), "a paused frame has no duplicate event");
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.engine->player(player)->slots[offhand_slot].empty() &&
                h.engine->entity(level, ignite.target)->creeper().ignited, "the close retains the action");
        for (bool observer : {false, true}) {
            const int number = observer ? h.witness : h.body;
            const auto direction = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(number)
                .u8(16).varint(1).varint(1).u8(255).take();
            const auto frames = h.seen(observer);
            int turns{};
            for (const auto& frame : frames) {
                const auto event = protocol::open_packet(frame).value();
                require(event.id == h.packet("set_entity_data"), "Silent suppresses the fuse and thaw omits the tool");
                if (frame == direction) ++turns;
            }
            require(turns == 1, "one initial fuse direction after thaw");
        }
    }
}

CIRCUIT_TEST("creeper sight and sound on a lethal strike retain the owner and honor Silent") {
    for (auto version : versions) for (bool silent : {false, true}) {
        Ignition h(version);
        h.equip({items::iron_sword, 1}, false, silent, true, 30, 1);
        for (int tick = 0; tick < 22; ++tick) h.tick();
        h.drain();
        h.input(h.play("interact").varint(h.body).varint(1).boolean(false).take());
        h.tick();
        for (bool peer : {false, true}) {
            const int number = peer ? h.witness : h.body;
            const auto bytes = h.seen(peer);
            const auto hurt = std::ranges::find(bytes, h.wire.damage_event(number, 34, h.actor, h.actor));
            const auto death = std::ranges::find(bytes, h.wire.entity_event(number, 3));
            require(hurt < death && death != bytes.end(), "attack and death retain a live network identity");
            const auto cue = std::ranges::find_if(bytes, [&](const auto& frame) {
                auto packet = protocol::open_packet(frame).value();
                return packet.id == h.packet("sound") && packet.fields.varint() == (h.bundle.protocol == 769 ? 394 : 396)
                    && packet.fields.varint() == 5;
            });
            require(silent ? cue == bytes.end() : hurt < cue && cue < death, "death sound between injury and status");
        }
    }
}

CIRCUIT_TEST("creeper blast holds the source through damage and delivers the zero push before removal") {
    for (auto version : versions) {
        Ignition h(version);
        h.equip({items::fire_charge, 1}, false, false, false, 3);
        h.ignite();
        h.tick();
        h.tick();
        h.drain();
        h.tick();
        for (bool peer : {false, true}) {
            const int number = peer ? h.witness : h.body;
            const auto bytes = h.seen(peer);
            const auto damage = std::ranges::find(bytes, h.wire.damage_event(h.actor, 35, number, number));
            // At the radius the scale reaches zero. Both releases
            // retain the sign of the negative z direction on the wire.
            const auto burst = std::ranges::find(bytes, h.wire.explosion({.5, 0, 2.5}, Vec3{0, 0, -0.0}, false));
            const auto gone = std::ranges::find(bytes, h.wire.remove_entities({number}));
            require(damage < burst && burst < gone && gone != bytes.end(), "source, impulse, retirement");
            require(std::ranges::count_if(bytes, [&](const auto& frame) {
                return protocol::open_packet(frame)->id == h.packet("explode");
            }) == 1, "one blast per viewer");
            require(std::ranges::none_of(bytes, [&](const auto& frame) {
                return protocol::open_packet(frame)->id == h.packet("hurt_animation");
            }), "an explosion does not play the direct attack animation");
        }
        require(h.engine->player(player)->avatar->living.health == 19, "one health point at the inclusive radius");
    }
}

CIRCUIT_TEST("primed TNT is named by the wounds of a player and a creature before its blast") {
    using namespace gameplay;
    for (auto version : versions) {
        Ignition h(version);
        h.equip({items::flint_and_steel, 1});
        const auto types = std::vector{h.packet("add_entity"), h.packet("damage_event"), h.packet("explode"),
                                       h.packet("remove_entities")};
        h.tick({SetBlock{{5, 0, 0}, registry_block("tnt").raw(), std::nullopt}});
        h.drain();
        h.tick({SetBlock{{6, 0, 0}, BlockState::of(BlockType::redstone_block).raw(), std::nullopt}});
        std::vector<Bytes> own, other;
        for (int turn = 0; turn < 90; ++turn) {
            h.tick();
            for (auto& frame : h.selected(types)) own.push_back(std::move(frame));
            for (auto& frame : h.selected(h.observer, h.cursor, types)) other.push_back(std::move(frame));
        }
        for (const bool peer : {false, true}) {
            const auto& frames = peer ? other : own;
            int bomb{}, step{};
            std::set<int> wounded;
            for (const auto& frame : frames) {
                auto open = protocol::open_packet(frame).value();
                auto& r = open.fields;
                if (open.id == types[0] && !bomb) bomb = r.varint().value();
                else if (open.id == types[1]) {
                    require(wounded.insert(r.varint().value()).second, "one wound each");
                    const int type = r.varint().value(), author = r.varint().value(), body = r.varint().value();
                    require(author == 0 && body == bomb + 1,
                            std::format("no author, but the body of the TNT: type {}, {} and {} for {}", type, author, body, bomb));
                    require(step == 0, "wounds come before the blast");
                } else if (open.id == types[2]) {
                    require(step == 0 && r.f64().value() > 4., "one blast at the TNT");
                    step = 1;
                }
            }
            require(bomb && step == 1 && wounded.size() == 3 && wounded.contains(h.actor) &&
                    wounded.contains(peer ? h.witness : h.body), "both players and the creeper are wounded");
            require(std::ranges::contains(frames, h.wire.remove_entities({bomb})), "the TNT is gone");
        }
        require(h.engine->player(player)->avatar->living.health < 20.f, "the player is hurt");
    }
}

CIRCUIT_TEST("a blast that takes no health away still reaches its viewers") {
    using namespace gameplay;
    // A wolf's armor absorbs a whole hit. A second TNT can exceed the first by
    // less than the health can express.
    for (auto version : versions) for (const bool dog : {true, false}) {
        Ignition h(version, true);
        SpawnGroundMob mob{.species = dog ? GroundSpecies::wolf : GroundSpecies::iron_golem, .position = {4.5, 0., 8.5}, .no_ai = true};
        if (dog) {
            mob.equipment = EquipmentProfile::initial(mob.species);
            mob.equipment->at(GearSlot::body) = {items::wolf_armor, 1};
            mob.health = mob.equipment->maximum(mob.species);
        } else mob.health = 90.f;
        SummonEntity first{"minecraft:tnt", {4.5, 0., 13.5000002}, {}}, second{"minecraft:tnt", {4.5, 0., 3.5}, {}};
        first.fuse = second.fuse = 3;
        std::vector<CommandBody> act{mob, first};
        if (!dog) act.push_back(second);
        h.drain();
        h.tick(std::move(act));
        for (int i = 0; i < 6; ++i) h.tick();
        const auto expected = dog ? 1 : 2;
        const auto frames = h.selected({h.packet("damage_event"), h.packet("explode")});
        const auto blasts = std::ranges::count_if(frames, [&](const auto& f) { return protocol::open_packet(f)->id == h.packet("explode"); });
        require(blasts == expected && std::ssize(frames) - blasts >= 1,
                std::format("{} blasts and {} wounds of {}", blasts, frames.size() - blasts, dog ? "a wolf" : "a golem"));
        const auto state = h.engine->dump();
        require(std::ranges::contains(state.overworld().entities, dog ? EntityKind::wolf : EntityKind::iron_golem, &Entity::kind),
                "the victim remains");
    }
}

CIRCUIT_TEST("viewers see endermen leave a blast that hurts them") {
    using namespace gameplay;
    for (auto version : versions) {
        Ignition h(version, true);
        SummonEntity bomb{"minecraft:tnt", {8.5, 0., 8.5}, {}};
        bomb.fuse = 3;
        std::vector<CommandBody> act;
        for (int x = 3; x < 15; x += 2) for (int z : {4, 13})
            act.push_back(SpawnGroundMob{.species = GroundSpecies::enderman, .position = {x + .5, 0., z + .5}, .health = 40.f, .no_ai = true});
        act.push_back(bomb);
        h.tick(std::move(act));
        const auto before = h.engine->dump().overworld().entities;
        h.drain();
        for (int i = 0; i < 4; ++i) h.tick();
        const auto after = h.engine->dump().overworld().entities;
        int moved = 0;
        for (const auto& e : after) for (const auto& old : before)
            moved += e.id == old.id && std::hypot(e.position.x - old.position.x, e.position.z - old.position.z) > 1.;
        const auto frames = h.selected({h.packet("damage_event"), h.packet("explode")});
        require(moved && frames.size() == 13 && protocol::open_packet(frames.back())->id == h.packet("explode"),
                std::format("{} moved, {} packets", moved, frames.size()));
    }
}

CIRCUIT_TEST("the blast of an anchor wounds a creature from the center of its block") {
    for (auto version : versions) {
        Ignition h(version);
        h.equip({});
        h.tick({place({3, 0, 0}, registry_block("respawn_anchor", {{"charges", "1"}}))});
        h.drain();
        h.input(h.play("use_item_on").varint(0).position({3, 0, 0}).varint(1).f32(.5f).f32(.5f).f32(.5f)
                  .boolean(false).boolean(false).varint(1).take());
        h.tick();
        for (const bool peer : {false, true}) {
            const auto frames = h.seen(peer);
            const auto wound = std::ranges::find(frames, h.wire.damage_event(peer ? h.witness : h.body, 1, -1, -1, Vec3{3.5, .5, .5}));
            const auto blast = std::ranges::find_if(frames, [&](const auto& frame) {
                return protocol::open_packet(frame)->id == h.packet("explode");
            });
            require(wound != frames.end() && blast != frames.end() && wound < blast, "the wound names the block, then the blast follows");
        }
    }
}

CIRCUIT_TEST("creeper blast separates a raw push from shielded and ordinary first velocities") {
    for (auto version : versions) for (const bool guarded : {false, true}) {
        Ignition h(version);
        h.equip({items::fire_charge, 1}, false, false, true, 3);
        h.ignite();
        h.tick({SetPlayerSlot{player, offhand_slot, {items::shield, 1}}});
        h.tick();
        h.drain();
        std::vector<CommandBody> actions{PlayerMove{player, spawn, 0, 0, true}};
        if (guarded) actions.emplace_back(PlayerShield{player, offhand_slot});
        h.tick(std::move(actions));
        const auto& events = h.engine->events();
        const auto victim = std::ranges::find_if(events, [](const TraceRecord& e) {
            return e.kind == TraceKind::player_hurt && PlayerKey{e.a, e.b} == player;
        });
        require(victim != events.begin() && victim != events.end() && events.end() - victim >= 2 &&
                victim[-1].kind == TraceKind::creeper_blast_source && (victim->c & hurt_event::impulse) &&
                victim[1].kind == TraceKind::player_impulse, "the injury owns a separate movement record");
        const auto raw = h.wire.explosion({.5, 0, 2.5}, Vec3{0, .31471087134407905, -.3885319387873416}, false);
        const auto velocity = h.wire.entity_motion(h.actor, {0, guarded ? .622017 : .15318466, guarded ? .0608616 : -.2121385});
        for (bool peer : {false, true}) {
            const auto frames = h.selected(peer ? h.observer : h.id, peer ? h.cursor : h.read,
                                           {h.packet("damage_event"), h.packet("explode"), h.packet("remove_entities"),
                                            h.packet("entity_event"), h.packet("set_entity_motion")});
            const auto number = peer ? h.witness : h.body;
            const auto blast = std::ranges::find(frames, raw);
            const auto retired = std::ranges::find(frames, h.wire.remove_entities({number}));
            const auto motion = std::ranges::find(frames, velocity);
            require(blast < retired && retired < motion &&
                    std::ranges::count(frames, velocity) == 1 + peer - guarded,
                    "the guarded owner receives only the radial push while observers track the reflected step");
            require(std::ranges::contains(frames, h.wire.entity_event(h.actor, 29)) ==
                    (guarded && h.bundle.protocol == 769), "legacy shield event");
            require(std::ranges::contains(frames, h.wire.damage_event(h.actor, 35, number, number)) == !guarded,
                    "a successful guard suppresses the damage notification");
        }
        require(h.engine->player(player)->avatar->living.health == (guarded ? 20.f : 8.5f), "guarded and unguarded health");
    }
}

CIRCUIT_TEST("creeper rejoin advertises the charged live fuse without playing the ignition again") {
    for (auto version : versions) {
        Ignition h(version);
        h.equip({items::flint_and_steel, 1}, false, false, true);
        h.ignite();
        h.tick();
        storage::Checkpoint point{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto loaded = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        const auto& before = loaded.state.overworld().entities.front();
        require(before.creeper().ignited && before.creeper().powered && before.creeper().swell == 1,
                "the native snapshot preserves the in-progress fuse");
        Host replay(version, portal_rules, &loaded.state, 0, false, {}, false, 2, false, engine_under_test());
        replay.join();
        replay.tick();
        const int add = replay.packet("add_entity"), meta = replay.packet("set_entity_data"), sound = replay.packet("sound");
        const auto frames = replay.selected({add, meta, sound});
        int number{}, states{};
        for (const auto& frame : frames) {
            auto message = protocol::open_packet(frame).value();
            if (message.id == add) {
                require(!number, "a single loaded creeper");
                number = message.fields.varint().value();
                require(message.fields.uuid() == protocol::Uuid{before.uuid.high, before.uuid.low}, "the same living identity");
            } else if (message.id == sound) {
                require(message.fields.varint() != (h.bundle.protocol == 769 ? 396 : 398), "no repeated hiss");
            } else if (number) {
                const auto state = protocol::Writer{}.varint(meta).varint(number).u8(5).varint(8).boolean(true)
                    .u8(9).varint(3).f32(20).u8(15).varint(0).u8(1).u8(16).varint(1).varint(1)
                    .u8(17).varint(8).boolean(true).u8(18).varint(8).boolean(true).u8(255).take();
                states += frame == state;
            }
        }
        require(number && states == 1, "one full subscription with the live direction, charge and ignition");
    }
}

CIRCUIT_TEST("an eye carries a single display item and retains command motion") {
    using namespace circuit::contracts;
    for (auto version : versions) {
        Host h(version,portal_rules);
        const std::array<std::string_view,3> point{"0.5","-60","2.5"};
        const auto summon = [&](std::string_view tag) {
            return view::eye_summon(h.bundle,h.wire,DimensionId::overworld,{},point,tag);
        };
        auto eye = summon(R"({Item:{id:"minecraft:apple",count:7},Motion:[0.5d,0.1d,-0.5d],Glowing:1b})");
        require(eye && eye->eye && eye->eye->item == ItemStack{circuit::gameplay::items::apple,1} &&
                eye->eye->glowing && eye->velocity == Vec3{.5,.1,-.5} && !eye->ominous_item,
                "capital Item and single count");
        require(!summon("{spawn_item_after_ticks:1}"),"no spawner option");
        // As for the recorded throws: only the older release takes the angles of a short list.
        const auto turned = summon("{Rotation:[5f]}");
        require(turned && turned->eye->yaw == (h.bundle.protocol == 769 ? 5.f : 0.f) && !turned->eye->pitch,
                "a short list is no error");
    }
}

CIRCUIT_TEST("display vectors, response fields and text components use the observed metadata slots") {
    using namespace circuit::contracts;
    using enum ExhibitType;
    for (auto version : versions) {
        Host h(version,portal_rules);
        const bool modern = h.bundle.protocol == 772;
        const std::array<std::string_view,3> point{"0.5","-60","2.5"};
        const auto summon = [&](std::string_view name,std::string_view tag) {
            return view::exhibit_summon(h.bundle,h.wire,name,DimensionId::overworld,{},point,tag);
        };
        auto zone = summon("interaction","{width:2.25f,height:1.75f,response:1b,Tags:[pivot]}");
        require(zone && zone->exhibit && zone->exhibit->object.valid(interaction),"interaction fields");
        const auto meta = h.packet("set_entity_data");
        const auto hit = h.wire.exhibit_metadata(7,interaction,zone->exhibit->object,{},0);
        require(hit == protocol::Writer{}.varint(meta).varint(7).u8(8).varint(3).f32(2.25f)
                .u8(9).varint(3).f32(1.75f).u8(10).varint(8).boolean(true).u8(255).take(),"interactive dimensions");
        const auto art = summon("block_display",R"({block_state:{Name:"minecraft:stone"},start_interpolation:2,transformation:{translation:[1f,2f,-3f]},brightness:{sky:12,block:3}})");
        require(art && art->exhibit && art->exhibit->object.state == gameplay::blocks::stone().raw(),"registry state");
        const auto data = h.wire.exhibit_metadata(13,block,art->exhibit->object,{},1);
        require(data == protocol::Writer{}.varint(meta).varint(13).u8(8).varint(1).varint(2)
                .u8(11).varint(modern ? 33 : 29).f32(1).f32(2).f32(-3)
                .u8(16).varint(1).varint((12<<20)|(3<<4)).u8(23).varint(14).varint(1).u8(255).take(),
                "non-default transform values and packed light");
        const auto word = summon("text_display",modern ? R"({text:"sun",alignment:"right",shadow:1b})" :
                                                         R"({text:'{"text":"sun"}',alignment:"right",shadow:1b})");
        require(word && word->exhibit,"native text");
        const auto caption = h.wire.exhibit_metadata(22,text,word->exhibit->object,{},0);
        auto expected = protocol::Writer{};
        expected.varint(meta).varint(22).u8(23).varint(5);
        protocol::nbt::write_network(expected,protocol::nbt::Tag::string("sun"));
        require(caption == expected.u8(27).varint(0).u8(17).u8(255).take(),"same network text and style");
        require(!summon("interaction","{brightness:{sky:1,block:1}}") && !summon("marker","{data:4}") &&
                !summon("text_display","{brightness:{sky:16,block:8}}"),"cross-type and invalid data");
    }
}

CIRCUIT_TEST("wall metadata and summon directions use the release-specific registry and slots") {
    using namespace circuit::contracts;
    for (auto version : versions) {
        Host h(version,portal_rules);
        const bool modern = h.bundle.protocol == 772;
        const std::array<std::string_view,3> point{"0.5","-59","2.5"};
        const auto read = [&](std::string_view kind,std::string_view tag) {
            return view::wall_summon(h.bundle,h.wire,kind,DimensionId::overworld,{},point,tag);
        };
        for (const auto kind : {"item_frame", "glow_item_frame"}) {
            const auto still = read(kind, "{NoAI:1b,NoGravity:1b,Silent:1b,Facing:3b}");
            const auto plain = read(kind, "{NoGravity:1b,Silent:1b,Facing:3b}");
            require(still && plain && still->hanging == plain->hanging, "NoAI leaves the frame unchanged");
        }
        const auto frame = read("glow_item_frame",R"({Facing:2b,Item:{id:"minecraft:apple",count:3},ItemRotation:6b,Invisible:1b})");
        require(frame && frame->hanging && frame->hanging->object.item.count == 1 &&
                frame->hanging->object.rotation == 6 && frame->hanging->object.invisible &&
                frame->hanging->object.center(false) == Vec3{.5,-58.5,2.96875},"clamped item, facing and center");
        const auto art = read("painting",R"({variant:"minecraft:skull_and_roses",facing:0b})");
        require(art && art->hanging && art->hanging->object.center(true) == Vec3{1.,-58.,2.03125} &&
                !read("painting","{Fixed:1b}") && !read("item_frame","{Facing:6b}") &&
                read("painting","{variant:dennis}"),"even canvas");
        // A release without the painting hangs the one of an unknown name
        // (talk_custom).
        const auto later = read("painting","{variant:dennis}"), unknown = read("painting","{variant:\"lab:nope\"}");
        require(unknown && (later->hanging->object == unknown->hanging->object) == !modern,"release membership");
        const auto id = h.packet("set_entity_data");
        const auto panel = h.wire.wall_metadata(17,{},false,false,2,24,{},{});
        auto data = protocol::Writer{};
        data.varint(id).varint(17);
        if (modern) data.u8(8).varint(12).varint(2);
        data.u8(modern ? 9 : 8).varint(modern ? 30 : 26).varint(modern ? 25 : 24).u8(255);
        require(panel == data.take(),"holder id follows the release's painting order");
        const auto cleared = h.wire.wall_metadata(17,{},false,false,{},{},server::WireStack{},{});
        require(cleared == protocol::Writer{}.varint(id).varint(17).u8(modern ? 9 : 8).varint(7).varint(0).u8(255).take(),
                "clear only the displayed stack");
        const auto turn = h.wire.wall_metadata(17,{},false,false,{},{},{},1);
        require(turn == protocol::Writer{}.varint(id).varint(17).u8(modern ? 10 : 9).varint(1).varint(1).u8(255).take(),
                "a rotation sends no item or direction");
    }
}

CIRCUIT_TEST("evoker fangs admit signed Warmup and full Owner without interpreting projectile tags") {
    using namespace circuit::contracts;
    for (auto version : versions) {
        Host h(version, portal_rules);
        const std::array<std::string_view, 3> pos{"1.5", "70", "2"};
        const auto read = [&](std::string_view nbt) {
            return view::fang_summon(h.bundle, DimensionId::overworld, {}, pos, nbt);
        };
        auto bite = read("{Warmup:-4,Owner:[I;-1,0,1,7],Rotation:[-60f,0f],Silent:1b,Tags:[jaw]}");
        require(bite && bite->fangs && bite->fangs->owner == PlayerKey{0xffffffff00000000ULL, 0x100000007ULL} &&
                bite->fangs->warmup == -4 && bite->fangs->yaw == -60.f && bite->fangs->silent &&
                bite->fangs->tags == std::vector<std::string>{"jaw"}, "spell identity");
        require(!read("{Owner:[I;2,3]}") && !read("{Warmup:2147483648L}") && !read("{HasBeenShot:1b}") &&
                !read("{spawn_item_after_ticks:3L}"), "closed summon fields");
    }
}

CIRCUIT_TEST("equipped summons distinguish the bare command and parse release-specific gear") {
    using namespace circuit::contracts;
    for (auto version : versions) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        const std::array<std::string_view, 3> point{"0.5", "0", "2.5"};
        const auto parse = [&](GroundSpecies kind, std::string_view literal) {
            return view::ground_mob_summon(h.bundle, h.wire, level, spawn, point, literal, kind);
        };
        using enum GroundSpecies;
        require(view::ground_mob_type("minecraft:piglin_brute") == piglin_brute &&
                view::ground_mob_type("armor_stand") == armor_stand && view::ground_mob_type("zoglin") == zoglin,
                "command names");
        const auto boss = parse(wither, "{Invul:137,Health:140.0f}");
        require(boss && boss->equipment && std::get<WitherData>(boss->equipment->data).invulnerable == 137,
                "wither charge is distinct from generic damage immunity");
        const auto face = parse(shulker, "{Color:4b,Peek:61b,AttachFace:4b}");
        require(face && face->equipment && std::get<ShulkerData>(face->equipment->data).peek == 61 &&
                !parse(guardian, "{Peek:20b}") && !parse(snow_golem, "{Invul:1}"), "typed shell fields");
        const auto ghost = parse(phantom, h.bundle.protocol == 769 ?
            "{Size:7,AX:4,AY:54,AZ:6}" : "{size:7,anchor_pos:[I;4,54,6]}");
        require(ghost && ghost->equipment &&
                std::get<PhantomData>(ghost->equipment->data).anchor == BlockPos{4,54,6} &&
                std::get<PhantomData>(ghost->equipment->data).size == 7, "phantom anchor and size");
        const auto leader = parse(pillager,
            "{PatrolLeader:1b,Patrolling:1b,Wave:2,patrol_target:[I;2,15,8],CanPickUpLoot:0b}");
        require(leader && !leader->natural && leader->equipment && leader->equipment->pickup &&
                leader->equipment->gear[0].empty(), "explicit pillager does not roll a crossbow");
        const auto& captain = std::get<RaiderData>(leader->equipment->data);
        require(captain.patrol == BlockPos{2, 15, 8} && captain.patrolling && captain.leader &&
                !captain.can_join && captain.wave == 2, "patrol target and flags");
        require(parse(vindicator, "{Johnny:1b}") && !parse(pillager, "{Johnny:1b}") &&
                !parse(pillager, "{patrol_target:[I;1,2]}") && !parse(vex, "{CanJoinRaid:1b}") &&
                !parse(evoker, "{StunTick:14}") && parse(ravager, "{StunTick:14}"), "typed role fields");
        const auto minion = parse(vex, h.bundle.protocol == 769 ?
            "{LifeTicks:79,BoundX:1,BoundY:21,BoundZ:-4}" :
            "{life_ticks:79,bound_pos:[I;1,21,-4],owner:[I;0,7,0,9]}");
        require(minion && minion->equipment &&
                std::get<VexData>(minion->equipment->data).bound == BlockPos{1, 21, -4} &&
                std::get<VexData>(minion->equipment->data).life == 79, "bound spirit");
        const auto flying = parse(happy_ghast, R"({Age:-50,ForcedAge:30,home_pos:[I;3,90,-8],home_radius:32,still_timeout:7})");
        if (h.bundle.protocol == 772) {
            require(flying && flying->equipment && flying->equipment->age == -50 && flying->equipment->forced_age == 30 &&
                    std::get<HappyGhastData>(flying->equipment->data) == HappyGhastData{{3,90,-8},32,7}, "young happy ghast");
            require(!parse(happy_ghast, "{home_radius:4}") && !parse(happy_ghast, "{still_timeout:-1}"),
                    "incomplete home and negative cooldown");
        } else require(!flying && !parse(happy_ghast, ""), "unavailable in the older release");
        const auto first = parse(horse, "");
        const auto explicit_horse = parse(horse, "{Variant:773,Age:-9,Tame:1b,Temper:85}");
        require(first && first->natural && first->health == 53.f && explicit_horse && !explicit_horse->natural &&
                explicit_horse->equipment && explicit_horse->equipment->age == -9 &&
                std::get<MountData>(explicit_horse->equipment->data).variant == 773, "horse defaults");
        const auto modern = h.bundle.protocol == 772;
        const auto blank = parse(piglin, "{}");
        constexpr auto saddle = R"({Age:0,equipment:{saddle:{id:"minecraft:saddle",count:1}},drop_chances:{saddle:2.0f}})";
        constexpr auto legacy = "{Saddle:1b,Age:0}";
        const auto lava = parse(strider, modern ? saddle : legacy);
        require(view::ground_mob_type("minecraft:strider") == strider && lava && lava->health == 20.f &&
                lava->equipment && lava->equipment->at(GearSlot::saddle) == ItemStack{gameplay::items::saddle, 1} &&
                lava->equipment->drop[7] == (modern ? 2.f : 0.f) && !parse(strider, modern ? legacy : saddle) &&
                !parse(strider, "{SaddleItem:{id:'minecraft:saddle',count:1}}"), "only one strider equipment dialect");
        const auto pack = parse(trader_llama, R"({Strength:3,Variant:2,DespawnDelay:141,ChestedHorse:1b,Items:[{Slot:8b,id:"minecraft:stone",count:6}]})");
        require(pack && pack->equipment && pack->equipment->inventory.size() == 9 &&
                pack->equipment->inventory[0].empty() &&
                pack->equipment->inventory.back() == ItemStack{gameplay::items::stone, 6} &&
                std::get<MountData>(pack->equipment->data).despawn == 141, "sparse llama cargo");
        const auto trap = parse(skeleton_horse, "{SkeletonTrap:1b,SkeletonTrapTime:77}");
        require(trap && trap->health == 15.f && trap->equipment &&
                std::get<MountData>(trap->equipment->data).trap_age == 77 &&
                std::get<MountData>(trap->equipment->data).trap, "armed horse");
        require(!parse(zombie_horse, "{SkeletonTrap:1b}") && !parse(mule, "{Strength:3}") &&
                !parse(horse, "{ChestedHorse:1b}") && !parse(llama, "{DespawnDelay:1}") &&
                !parse(llama, R"({Strength:1,ChestedHorse:1b,Items:[{Slot:3b,id:"minecraft:stone",count:1}]})") &&
                !parse(donkey, R"({ChestedHorse:1b,Items:[{Slot:0b,id:"minecraft:stone",count:1},{Slot:0b,id:"minecraft:stone",count:2}]})"),
                "reject foreign roles, overflowing and duplicate pack slots");
        const auto infant = parse(hoglin, "{Age:-50,CannotBeHunted:1b,TimeInOverworld:300}");
        require(blank && !blank->natural && blank->equipment->pickup == modern &&
                infant && infant->equipment->young() && std::get<NetherData>(infant->equipment->data).cannot_hunt,
                "piglins and hoglins use different baby and hunting fields");
        constexpr auto old = R"({Small:1b,ShowArms:1b,ArmorItems:[{},{},{},{id:"minecraft:iron_helmet",count:1}]})";
        constexpr auto recent = R"({Small:1b,ShowArms:1b,equipment:{head:{id:"minecraft:iron_helmet",count:1}}})";
        const auto statue = parse(armor_stand, modern ? recent : old);
        require(statue && !statue->equipment->at(GearSlot::head).empty() &&
                std::get<StandData>(statue->equipment->data).arms && !parse(armor_stand, modern ? old : recent),
                "stand equipment is release-specific");
        require(!parse(piglin, "{Age:-1}") && !parse(horse, "{Variant:7}") &&
                !parse(camel, "{Temper:101}") && !parse(zoglin, "{TimeInOverworld:100}"),
                "foreign and out-of-range fields");
    }
}
CIRCUIT_TEST("ground mob commands and tracking keep player construction separate from spider climbing") {
    for (auto version : versions) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        const std::array<std::string_view, 3> point{"0.5", "0", "2.5"};
        const auto parse = [&](std::string_view literal, GroundSpecies species) {
            return view::ground_mob_summon(h.bundle, h.wire, level, spawn, point, literal, species);
        };
        const auto flare = parse("{NoAI:1b,NoGravity:1b}", GroundSpecies::blaze);
        const auto spirit = parse("{}", GroundSpecies::ghast);
        const auto zero = parse("{ExplosionPower:0b}", GroundSpecies::ghast);
        require(view::ground_mob_type("minecraft:ghast") == GroundSpecies::ghast &&
                view::ground_mob_type("blaze") == GroundSpecies::blaze &&
                flare && flare->no_ai && flare->no_gravity && flare->health == 20.f &&
                spirit && spirit->ghast_power == 1 && spirit->health == 10.f &&
                zero && !zero->ghast_power, "flight and blast settings");
        require(!parse("{ExplosionPower:1b}", GroundSpecies::blaze) &&
                !parse("{ExplosionPower:-1b}", GroundSpecies::ghast) &&
                !parse("{ExplosionPower:9b}", GroundSpecies::ghast) &&
                !parse("{Health:11.0f}", GroundSpecies::ghast), "species, health and explosion bounds");
        const auto listener = GroundSpecies::warden;
        const auto natural = parse("", listener);
        const auto short_lived = parse("{}", listener);
        const auto timed = parse(R"({Brain:{memories:{"minecraft:dig_cooldown":{value:{},ttl:1200L}}}})", listener);
        require(view::ground_mob_type("minecraft:warden") == listener &&
                natural && natural->natural && natural->health == 500.f && short_lived &&
                !short_lived->natural && !short_lived->warden_dig && timed && timed->warden_dig == 1200,
                "natural and explicit dig clocks");
        for (auto bad : {R"({Brain:{memories:{"minecraft:dig_cooldown":{value:{},ttl:1201L}}}})",
                         R"({Brain:{memories:{"minecraft:dig_cooldown":{value:{},ttl:0L}}}})",
                         R"({Brain:{memories:{"minecraft:unknown":{value:{},ttl:3L}}}})",
                         "{AngerTime:1}", "{Health:501f}"})
            require(!parse(bad, listener), "invalid warden brain or health");
        const auto sound = protocol::Writer{}.varint(h.packet("sound")).varint(h.bundle.protocol == 769 ? 1551 : 1592)
            .varint(5).i32(4).i32(-480).i32(20).f32(3.f).f32(1.f).i64(55).take();
        require(h.wire.warden_sound(WardenSound::boom, 4, -480, 20, 1.f, 55) == sound,
                "a sonic boom uses a hostile positional cue");
        const auto tall = GroundSpecies::enderman;
        const auto held = parse(R"({AngerTime:32,AngryAt:[I;0,4,-1,-2],carriedBlockState:{Name:"minecraft:chest"}})", tall);
        require(held && held->health == 40.f && held->carried && held->anger_time == 32 &&
                held->angry_at == PlayerKey{4, UINT64_MAX - 1} &&
                view::ground_mob_type("minecraft:enderman") == tall, "anger and default block properties");
        for (auto bad : {R"({carriedBlockState:{Name:"minecraft:chest",Properties:{facing:"up"}}})",
                         R"({carriedBlockState:{Name:"minecraft:stone",Data:{}}})",
                         "{AngryAt:[I;1,2,3,4]}", "{AngerTime:-1}", "{AngerTime:65536}", "{Size:0}"})
            require(!parse(bad, tall), "no ambiguous enderman data");
        for (auto shape : {GroundSpecies::slime, GroundSpecies::magma_cube}) {
            const auto bare = parse("", shape);
            const auto empty = parse("{}", shape);
            const auto rich = parse("{Health:17.5f,Size:2,wasOnGround:1b,Silent:1b,Tags:[foo]}", shape);
            const auto huge = parse("{Size:127,Health:1200f}", shape);
            require(bare && bare->natural && bare->slime_size == 1 && !bare->implicit_health &&
                    empty && !empty->natural && empty->implicit_health && empty->slime_size == 1 &&
                    rich && rich->slime_size == 3 && rich->health == 9.f && !rich->implicit_health &&
                    rich->was_on_ground && rich->silent && rich->tags == std::vector<std::string>{"foo"} &&
                    huge && huge->slime_size == 127 && huge->health == 1024.f, "slime summon input");
            require(parse("{Size:-1}", shape)->slime_size == 1 && !parse("{Health:0f}", shape) &&
                    !parse("{PlayerCreated:0b}", shape) && !parse("{Size:2.5f}", shape) &&
                    !parse("{wasOnGround:3b}", shape), "slime compound types and lower cap");
        }
        require(view::ground_mob_type("slime") == GroundSpecies::slime &&
                view::ground_mob_type("minecraft:magma_cube") == GroundSpecies::magma_cube &&
                !parse("{Size:1}", GroundSpecies::silverfish), "exclusive species fields");
        constexpr auto iron = GroundSpecies::iron_golem, insect = GroundSpecies::silverfish;
        require(view::ground_mob_type("silverfish") == insect && view::ground_mob_type("minecraft:iron_golem") == iron &&
                !view::ground_mob_type("other:iron_golem") && !view::ground_mob_type("silverfish_egg"), "exact names");
        require(parse("", iron)->natural && parse("", iron)->health == 100 && parse("{}", insect)->health == 8 &&
                !parse("{}", insect)->natural && parse("{PlayerCreated:1b}", iron)->player_created,
                "only a bare summon selects natural creation");
        require(!parse("{PlayerCreated:1b}", insect) && !parse("{PlayerCreated:2b}", iron) &&
                !parse("{Health:8.01f}", insect) && !parse("{Health:100.1f}", iron) &&
                !parse("{AngerTime:5}", iron) && !parse("{Fuse:1s}", insect), "no borrowed state");
        server::Wire::PlayerData crossed{};
        crossed.player_created = true;
        crossed.climbing = false;
        bool rejected = false;
        try { (void)h.wire.player_data(27, crossed); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "even two byte fields cannot use index 16 together");
        h.join();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        h.command("summon minecraft:silverfish 0.5 0 2.5 {PlayerCreated:1b}");
        h.command("summon minecraft:iron_golem 0.5 0 2.5 {NoAI:1b,NoGravity:1b,PlayerCreated:1b}");
        h.tick();
        const auto world = h.engine->dump();
        const auto& actors = world.overworld().entities;
        require(actors.size() == 1 && actors.front().kind == EntityKind::iron_golem && actors.front().mob().player_created,
                "bad compound rejected before dispatch");
        const auto add = h.packet("add_entity"), meta = h.packet("set_entity_data");
        int id{}, count{};
        for (const auto& bytes : h.selected({add, meta})) {
            auto packet = protocol::open_packet(bytes).value();
            if (packet.id == add) {
                require(!id, "single appearance");
                id = packet.fields.varint().value();
                (void)packet.fields.uuid().value();
                require(packet.fields.varint() == (h.bundle.protocol == 769 ? 67 : 68), "iron golem wire id");
            } else if (id) {
                const auto data = protocol::Writer{}.varint(meta).varint(id).u8(5).varint(8).boolean(true)
                    .u8(9).varint(3).f32(100).u8(15).varint(0).u8(1).u8(16).varint(0).u8(1).u8(255).take();
                count += data == bytes;
            }
        }
        require(id && count == 2, "complete initial metadata and first tracking update");
    }
}

CIRCUIT_TEST("slime client metadata uses a size VarInt and independent small impact voices") {
    for (auto version : versions) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        const bool early = h.bundle.protocol == 769;
        using Cue = server::Wire::SlimeSound;
        for (std::uint8_t size : {1, 3, 127}) {
            server::Wire::PlayerData state{};
            state.slime_size = size;
            const auto expected = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(19)
                .u8(16).varint(1).varint(size).u8(255).take();
            require(h.wire.player_data(19, state) == expected, "size at 16");
            for (bool hot : {false, true}) {
                const auto id = hot ? (size == 1 ? early ? 818 : 856 : early ? 828 : 866) :
                                      (size == 1 ? early ? 1352 : 1393 : early ? 1297 : 1338);
                const auto bytes = protocol::Writer{}.varint(h.packet("sound")).varint(id).varint(5)
                    .i32(4).i32(-480).i32(20).f32(.4f * size).f32(.9f).i64(55).take();
                require(h.wire.slime_sound(Cue::death, size, hot, 4, -480, 20, .9f, 55) == bytes,
                        "species and multiplier select the voice");
            }
        }
        for (std::uint8_t size : {0, 1, 128}) {
            server::Wire::PlayerData bad{};
            bad.slime_size = size;
            if (size == 1) bad.player_created = false;
            bool rejected{};
            try { (void)h.wire.player_data(19, bad); } catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "out-of-range size or mixed metadata families");
        }
    }
}

CIRCUIT_TEST("ground mob clients hear one crack after damage crossing a golem threshold") {
    for (auto version : versions) for (bool guard : {false, true}) for (bool quiet : {false, true}) {
        Ignition h(version);
        h.tick({SpawnGroundMob{.species = guard ? GroundSpecies::iron_golem : GroundSpecies::silverfish,
                               .position = {.5, 0, 2.5}, .health = guard ? 75.f : 8.f, .no_ai = true,
                               .no_gravity = true, .persistent = true, .silent = quiet}});
        const bool early = h.bundle.protocol == 769;
        const auto add = h.packet("add_entity");
        const auto number = [&](const auto& bytes) {
            auto packet = protocol::open_packet(bytes).value();
            const auto id = packet.fields.varint().value();
            (void)packet.fields.uuid().value();
            require(packet.fields.varint() == (guard ? early ? 67 : 68 : early ? 107 : 109), "species wire id");
            return id;
        };
        const auto actor = number(h.selected({add}).at(0));
        const auto observer = number(h.selected(h.observer, h.cursor, {add}).at(0));
        for (int step = 0; step < 12; ++step) h.tick();
        h.drain();
        h.input(h.play("interact").varint(actor).varint(1).boolean(false).take());
        h.tick();
        for (bool peer : {false, true}) {
            const int id = peer ? observer : actor;
            const auto bytes = h.seen(peer);
            const auto damage = std::ranges::find(bytes, h.wire.damage_event(id, 34, h.actor, h.actor));
            require(damage != bytes.end(), "melee damage remains visible without audio");
            const auto cue = [&](int holder, int category) {
                return [&, holder, category](const auto& frame) {
                    auto packet = protocol::open_packet(frame).value();
                    return packet.id == h.packet("sound") && packet.fields.varint() == holder &&
                           packet.fields.varint() == category;
                };
            };
            const auto pain = std::ranges::find_if(bytes, cue(guard ? early ? 776 : 807 : early ? 1280 : 1321,
                                                               guard ? 6 : 5));
            const auto crack = cue(early ? 774 : 805, 6);
            require(quiet ? pain == bytes.end() : damage < pain && pain != bytes.end(), "hostile and neutral voices");
            require(std::ranges::count_if(bytes, crack) == (guard && !quiet ? 1 : 0) &&
                    (!guard || quiet || pain < std::ranges::find_if(bytes, crack)), "one crack and only after pain");
        }
    }
}

CIRCUIT_TEST("spider summon limits and byte-valued climbing metadata distinguish both forms") {
    for (auto version : versions) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        const std::array<std::string_view, 3> point{"0.5", "0", "2.5"};
        const auto parse = [&](std::string_view literal, bool cave) {
            return view::spider_summon(h.bundle, h.wire, level, spawn, point, literal, cave);
        };
        require(view::spider_type("spider") && view::spider_type("minecraft:cave_spider") &&
                !view::spider_type("custom:spider") && !view::spider_type("spider_extra"), "exact names");
        require(parse("", false)->natural && parse("", false)->health == 16.f &&
                !parse("{}", true)->natural && parse("{}", true)->health == 12.f, "defaults and explicit fields");
        require(!parse("{Health:13f}", true) && parse("{Health:13f}", false) &&
                !parse("{Fuse:2s}", false) && !parse("{Climbing:1b}", true), "species limits and transient data");
        server::Wire::PlayerData data{};
        for (bool contact : {false, true}) {
            data.climbing = contact;
            const auto metadata = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(27)
                .u8(16).varint(0).u8(contact).u8(255).take();
            require(h.wire.player_data(27, data) == metadata, "byte flags for both edges of the latch");
        }
        data.swell_direction = -1;
        bool rejected = false;
        try { (void)h.wire.player_data(27, data); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "two different metadata types cannot claim index 16");
        h.join();
        h.queue.admit(ticket(903, {}, 0), DimensionId::the_nether).value();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        h.command("summon minecraft:cave_spider 0.5 0 2.5 {Health:13f}");
        h.command("summon minecraft:spider 0.5 0 2.5 {NoAI:1b,NoGravity:1b,LeftHanded:1b,Silent:1b,Glowing:1b}");
        h.command("execute in the_nether run summon cave_spider 2 40 4 {NoAI:1b}");
        h.tick();
        const auto state = h.engine->dump();
        const auto& here = state.overworld().entities;
        const auto& there = state.level(DimensionId::the_nether).entities;
        require(here.size() == 1 && there.size() == 1 && here.front().kind == EntityKind::spider &&
                there.front().kind == EntityKind::cave_spider && there.front().spider().health == 12.f,
                "the requested dimension and each species' default health");
        const auto add = h.packet("add_entity"), meta = h.packet("set_entity_data");
        int number{}, count{};
        for (const auto& bytes : h.selected({add, meta})) {
            auto packet = protocol::open_packet(bytes).value();
            if (packet.id == add) {
                number = packet.fields.varint().value();
                (void)packet.fields.uuid().value();
                require(packet.fields.varint() == (h.bundle.protocol == 769 ? 117 : 119), "release-specific spider");
            } else if (number) {
                const auto image = protocol::Writer{}.varint(meta).varint(number).u8(0).varint(0).u8(64)
                    .u8(4).varint(8).boolean(true).u8(5).varint(8).boolean(true).u8(9).varint(3).f32(16)
                    .u8(15).varint(0).u8(3).u8(255).take();
                count += bytes == image;
            }
        }
        require(number && count == 2, "health and flags at birth and the first tracker update");
    }
}

CIRCUIT_TEST("spider death voice and damage reach the attacker and observer before retirement") {
    for (auto version : versions) for (bool cave : {false, true}) for (bool silent : {false, true}) {
        Ignition h(version);
        h.tick({SetPlayerSlot{player, hotbar_first, {items::iron_sword, 1}},
                SpawnSpider{.position = {.5, 0, 2.5}, .health = 1, .cave = cave, .no_ai = true,
                            .no_gravity = true, .persistent = true, .silent = silent}});
        const auto add = h.packet("add_entity");
        const auto number = [&](const auto& bytes) {
            auto packet = protocol::open_packet(bytes).value();
            const auto id = packet.fields.varint().value();
            (void)packet.fields.uuid().value();
            require(packet.fields.varint() == (cave ? 21 : h.bundle.protocol == 769 ? 117 : 119),
                    "each observer tracks the selected spider");
            return id;
        };
        const auto actor = number(h.selected({add}).at(0));
        const auto observer = number(h.selected(h.observer, h.cursor, {add}).at(0));
        for (int step = 0; step < 22; ++step) h.tick();
        h.drain();
        h.input(h.play("interact").varint(actor).varint(1).boolean(false).take());
        h.tick();
        for (bool peer : {false, true}) {
            const int id = peer ? observer : actor;
            const auto bytes = h.seen(peer);
            const auto hurt = std::ranges::find(bytes, h.wire.damage_event(id, 34, h.actor, h.actor));
            const auto death = std::ranges::find(bytes, h.wire.entity_event(id, 3));
            require(hurt < death && death != bytes.end(), "injury and death keep the shooter");
            const auto cue = std::ranges::find_if(bytes, [&](const auto& frame) {
                auto packet = protocol::open_packet(frame).value();
                return packet.id == h.packet("sound") && packet.fields.varint() == (h.bundle.protocol == 769 ? 1385 : 1426)
                    && packet.fields.varint() == 5;
            });
            require(silent ? cue == bytes.end() : hurt < cue && cue < death, "same voice for both forms");
        }
        for (int step = 0; step < 20; ++step) h.tick();
        require(h.engine->dump().overworld().entities.empty(), "remove the victim after its death interval");
        for (bool peer : {false, true}) {
            const int id = peer ? observer : actor;
            const auto bytes = h.seen(peer);
            const auto gone = protocol::Writer{}.varint(h.packet("remove_entities")).varint(1).varint(id).take();
            require(std::ranges::contains(bytes, gone), "each observer receives the matching removal");
        }
    }
}

CIRCUIT_TEST("both players hear an armor stand being placed") {
    for (const char* version : {"java-1.21.4", "java-1.21.8"}) {
        Ignition h(version);
        h.tick({SetPlayerSlot{player, hotbar_first, {items::armor_stand, 1}}, place({0, 0, 2}, blocks::stone())});
        h.drain();
        h.input(h.play("use_item_on").varint(0).position({0, 0, 2}).varint(1).f32(.5f).f32(1.f).f32(.5f)
                 .boolean(false).boolean(false).varint(1).take());
        for (int i = 0; i < 2; ++i) h.tick();
        const auto state = h.engine->dump();
        const auto& bodies = state.overworld().entities;
        require(bodies.size() == 1 && bodies[0].kind == EntityKind::armor_stand && bodies[0].position == Vec3{.5, 1, 2.5}, "one stand");
        for (const bool peer : {false, true}) {
            const auto bytes = h.seen(peer);
            const auto heard = std::ranges::count_if(bytes, [&](const auto& frame) {
                auto packet = protocol::open_packet(frame).value();
                return packet.id == h.packet("sound") && packet.fields.varint() == 82 && packet.fields.varint() == 4 &&
                       packet.fields.i32() == 4 && packet.fields.i32() == 8 && packet.fields.i32() == 20 &&
                       packet.fields.f32() == .75f && packet.fields.f32() == .8f;
            });
            require(heard == 1, "armor_stand.place among the blocks' sounds");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar

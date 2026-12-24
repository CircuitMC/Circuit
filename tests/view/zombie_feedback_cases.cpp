// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/storage/checkpoint.hpp>
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/wire.hpp"

namespace circuit::test {
namespace {
CIRCUIT_TEST("zombie and drowned wound sounds preserve the release and the water contact at impact") {
    using Voice = server::Wire::HostileVoice;
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        const auto expected = [&](int id) {
            return protocol::Writer{}.varint(version == 769 ? 0x6f : 0x6e).varint(id + 1)
                .varint(5).i32(4).i32(-480).i32(16).f32(1).f32(1.5f).i64(179).take();
        };
        const auto check = [&](Voice voice, int wound, int death) {
            require(wire.hostile_hurt_sound(voice, false, 4, -480, 16, 1.5f, 179) == expected(wound) &&
                    wire.hostile_hurt_sound(voice, true, 4, -480, 16, 1.5f, 179) == expected(death),
                    "observed hostile sound holders and fixed point positions");
        };
        if (version == 769) {
            check(Voice::husk, 760, 759);
            check(Voice::wither_skeleton, 1585, 1584);
            check(Voice::zombie, 1635, 1630);
            check(Voice::drowned, 470, 468);
            check(Voice::submerged, 471, 469);
            check(Voice::endermite, 506, 505);
        } else {
            check(Voice::husk, 786, 785);
            check(Voice::wither_skeleton, 1626, 1625);
            check(Voice::zombie, 1711, 1706);
            check(Voice::drowned, 482, 480);
            check(Voice::submerged, 483, 481);
            check(Voice::endermite, 518, 517);
        }
    }
}
} // namespace
} // namespace circuit::test

namespace circuit::test::avatar {
namespace {
WorldDump arena(const char* version, bool drowned, Vec3 at, bool wet = false) {
    Host seed(version, portal_rules);
    seed.tick({ticket(7, {}, 1), SetDifficulty{2}, SetDayTime{18000}});
    if (wet) seed.tick({place(block_of(at), blocks::water_source())});
    auto state = seed.engine->dump();
    auto& body = state.level(level).entities.emplace_back(drowned ? EntityKind::drowned : EntityKind::zombie);
    body.assign_spawn_id({state.next_entity_id++});
    body.uuid = {99, body.id.value};
    body.position = at;
    body.on_ground = true;
    body.seeded = true;
    body.zombie().persistent = true;
    return state;
}

struct Duel : Host {
    net::ConnId bob{};
    std::size_t offset{};
    std::array<int, 3> ids{};
    Duel(const char* version, const WorldDump& scene)
        : Host(version, portal_rules, &scene, 0, true, {}, false, 2, false, engine_under_test()) {
        join();
        auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        tick();
        for (bool self : {true, false}) {
            for (const auto& bytes : packets(self, {packet("add_entity")})) {
                auto frame = protocol::open_packet(bytes).value();
                const int number = frame.fields.varint().value();
                const auto uuid = frame.fields.uuid().value();
                if (uuid.high != 99) continue;
                auto& seen = ids.at(uuid.low);
                require(!seen || seen == number, "the entity number is shared");
                seen = number;
            }
            require(ids[1] != 0, "the target is already visible");
        }
    }
    std::vector<Bytes> packets(bool self, const std::vector<int>& types) {
        return self ? selected(types) : selected(bob, offset, types);
    }
};

std::size_t once(const std::vector<Bytes>& frames, const Bytes& expected) {
    require(std::ranges::count(frames, expected) == 1, "one ordered contact packet");
    return std::ranges::find(frames, expected) - frames.begin();
}

bool contains(const Bytes& bytes, std::string_view word) {
    return std::ranges::search(bytes, std::as_bytes(std::span{word})).begin() != bytes.end();
}

CIRCUIT_TEST("zombie melee keeps the target, wound pitch and submerged death sound for both viewers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int mode = 0; mode < 3; ++mode) {
        const bool drowned = mode != 0, young = mode == 1, fatal = mode == 2;
        auto scene = arena(version, drowned, {.5, 0, 2.1}, fatal);
        auto& mob = scene.level(level).entities.front().zombie();
        mob.no_ai = mob.no_gravity = true;
        mob.baby = young;
        if (fatal) mob.health = 1;
        Duel h(version, scene);
        h.tick({SetPlayerSlot{player, 36, {items::iron_sword, 1}}});
        for (int step = 0; step < 20; ++step) h.tick();
        h.packets(true, {});
        h.packets(false, {});
        h.input(h.play("interact").varint(h.ids[1]).varint(1).boolean(false).take());
        h.tick();
        const auto& records = h.engine->events();
        const auto hit = std::ranges::find(records, TraceKind::hostile_hurt, &TraceRecord::kind);
        require(hit != records.end() && hit->a == 1 && bool(hit->c & strike::killed) == fatal &&
                bool(hit->c & strike::drowned) == drowned && bool(hit->c & strike::submerged) == fatal,
                "melee identity and wet flag at the moment of contact");
        const auto owner = h.sessions.find(h.id)->number;
        const auto early = h.bundle.protocol == 769;
        const auto holder = fatal ? (early ? 470 : 482) : drowned ? (early ? 471 : 483) : (early ? 1636 : 1712);
        for (bool self : {true, false}) {
            const auto sound = h.packet("sound");
            const auto frames = h.packets(self, {sound, h.packet("damage_event"), h.packet("entity_event")});
            const auto injury = once(frames, h.wire.damage_event(h.ids[1], 34, owner, owner));
            std::size_t sound_at = frames.size();
            for (std::size_t i = 0; i < frames.size(); ++i) {
                auto f = protocol::open_packet(frames[i]).value();
                if (f.id != sound || f.fields.varint() != holder) continue;
                require(sound_at == frames.size() && f.fields.varint() == 5, "one hostile cue");
                f.fields.i32().value();
                f.fields.i32().value();
                f.fields.i32().value();
                require(f.fields.f32() == 1.f, "hostile volume");
                const float pitch = f.fields.f32().value();
                require(young ? pitch >= 1.3f && pitch <= 1.7f : pitch >= .8f && pitch <= 1.2f, "age pitch");
                sound_at = i;
            }
            require(injury < sound_at && sound_at < frames.size(), "wound before sound");
            if (fatal) require(sound_at < once(frames, h.wire.entity_event(h.ids[1], 3)), "death follows its cue");
        }
    }
}

CIRCUIT_TEST("zombie projectiles distinguish a thrown contact from an embedded arrow above ten health") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool snow : {false, true}) {
        auto scene = arena(version, snow, {4.5, 0, 7.5});
        auto& bodies = scene.level(level).entities;
        bodies.front().zombie().no_ai = true;
        auto& flight = bodies.emplace_back(snow ? EntityKind::snowball : EntityKind::arrow);
        flight.assign_spawn_id({scene.next_entity_id++});
        flight.uuid = {99, 2};
        flight.position = {2., .3, 7.5};
        flight.velocity = {1.5, 0, 0};
        if (snow) flight.snowball().thrown = SnowballThrow{player};
        else flight.arrow().shot.emplace().owner = player;
        Duel h(version, scene);
        require(h.ids[2], "flight visible before contact");
        h.tick();
        const auto& records = h.engine->events();
        const auto hit = std::ranges::find(records, TraceKind::hostile_projectile_hurt, &TraceRecord::kind);
        require(hit != records.end() && hit - records.begin() >= 2 && hit[-2].kind == TraceKind::animal_arrow_sound &&
                (hit[-2].c & animal_arrow_event::zombie) && bool(hit[-2].c & animal_arrow_event::drowned) == snow &&
                hit[-1].kind == TraceKind::player_arrow_source && hit[-1].c == 2, "hostile triple");
        const auto body = h.engine->entity(level, {1});
        require(body && body->zombie().health > 10 && (body->zombie().health == 20) == snow, "full hostile range");
        for (bool self : {true, false}) {
            const auto frames = h.packets(self, {h.packet("damage_event"), h.packet("entity_event"), h.packet("remove_entities")});
            const auto owner = h.sessions.find(h.id)->number;
            const auto hit_at = once(frames, h.wire.damage_event(h.ids[1], snow ? 43 : 0, owner, h.ids[2]));
            const auto gone = once(frames, h.wire.remove_entities({h.ids[2]}));
            require(hit_at < gone, "the direct source is still present at impact");
            if (snow) require(hit_at < once(frames, h.wire.entity_event(h.ids[2], 3)), "snowball fragments follow damage");
        }
    }
}

CIRCUIT_TEST("zombie and drowned swings cover shield response and the real killer in both death messages") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int mode = 0; mode < 3; ++mode) {
        const bool guarded = mode == 0, drowned = mode == 2;
        auto scene = arena(version, drowned, {.5, 0, 1.4});
        auto& inv = scene.players.emplace_back();
        inv.player = player;
        auto& avatar = inv.avatar.emplace();
        avatar.position = spawn;
        avatar.game_mode = 0;
        avatar.living.health = guarded ? 20 : 1;
        if (guarded) inv.slots[offhand_slot] = {items::shield, 1};
        auto& mob = scene.level(level).entities.front();
        mob.tick_count = 1;
        mob.zombie().activity.target = player;
        mob.zombie().activity.attack_delay = 2;
        Duel h(version, scene);
        const auto victim = h.sessions.find(h.id)->number;
        std::vector<CommandBody> actions{PlayerMove{player, spawn, 0, 0, true}};
        if (guarded) actions.emplace_back(PlayerShield{player, offhand_slot});
        h.tick(std::move(actions));
        const auto& events = h.engine->events();
        const auto strike = std::ranges::find(events, TraceKind::hostile_attack, &TraceRecord::kind);
        require(strike != events.end() && events.end() - strike >= 2 && strike[1].kind == TraceKind::player_hurt &&
                bool(strike[1].c & hurt_event::blocked) == guarded, "one swing reaches the selected hand");
        for (bool self : {true, false}) {
            const auto frames = h.packets(self, {h.packet("animate"), h.packet("entity_event"), h.packet("damage_event"),
                h.packet("player_combat_kill"), h.packet("system_chat"), h.packet("sound")});
            const auto swing = once(frames, h.wire.animate(h.ids[1], 0));
            const auto harm = h.wire.damage_event(victim, 28, h.ids[1], h.ids[1]);
            if (guarded) {
                require(std::ranges::find(frames, harm) == frames.end(), "no damage through a shield");
                if (h.bundle.protocol == 769) require(swing < once(frames, h.wire.entity_event(victim, 29)), "shield status");
                else require(std::ranges::any_of(frames, [&](const auto& bytes) {
                    auto f = protocol::open_packet(bytes).value();
                    return f.id == h.packet("sound") && f.fields.varint() == 1299;
                }), "shield sound");
                continue;
            }
            const auto damage = once(frames, harm);
            require(swing < damage && damage < once(frames, h.wire.entity_event(victim, 3)), "swing, damage, death");
            const auto lines = std::ranges::count_if(frames, [&](const auto& bytes) {
                return contains(bytes, "death.attack.mob") && contains(bytes, protocol::Uuid{99, 1}.text()) &&
                    contains(bytes, drowned ? "entity.minecraft.drowned" : "entity.minecraft.zombie") &&
                    contains(bytes, h.bundle.protocol == 769 ? "hoverEvent" : "hover_event");
            });
            require(lines == 1 + self, "the death screen and public message match this attacker");
        }
    }
}

CIRCUIT_TEST("a drowned that was a zombie on a lead is announced with the link to its fence") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto scene = arena(version, false, {2.5, 0, 3.5});
        constexpr BlockPos post{4, 0, 3};
        auto& prior = scene.level(level).entities.front();
        prior.zombie().in_water_time = 600;
        prior.zombie().conversion_time = 2;
        require(prior.set_leash(Leash{.fence = post}), "a zombie on a lead");
        Host h(version, portal_rules, &scene, 1, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({place(post, registry_block("oak_fence"))});
        const auto types = std::vector{h.packet("set_entity_link")};
        require(!h.selected(types).empty(), "the zombie is tied");
        int number{};
        for (int i = 0; i < 4 && !number; ++i) {
            h.tick();
            for (const auto& bytes : h.selected({h.packet("add_entity"), h.packet("set_entity_link")})) {
                auto row = protocol::open_packet(bytes).value();
                if (row.id == h.packet("set_entity_link")) {
                    if (row.fields.i32() == number) number = -1;
                } else {
                    const int id = row.fields.varint().value();
                    (void)row.fields.uuid();
                    if (row.fields.varint() == 36) number = id;
                }
            }
            if (number > 0) {
                // The link can follow on the next turn.
                h.tick();
                const auto links = h.selected(types);
                require(std::ranges::any_of(links, [&](const auto& bytes) {
                    return protocol::open_packet(bytes).value().fields.i32() == number;
                }), "the new body is tied");
                number = -1;
            }
        }
        require(number == -1, "a drowned on the same lead");
    }
}

CIRCUIT_TEST("drowned conversion publishes one new identity before removal and never replays 1040 after reload") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool burning : {false, true}) {
        auto scene = arena(version, false, {2.5, 0, 3.5});
        auto& prior = scene.level(level).entities.front().zombie();
        prior.in_water_time = 600;
        prior.conversion_time = 1;
        prior.activity.arrow_fire = burning ? 125 : 0;
        const auto saved = [&](WorldDump state) {
            storage::Checkpoint point{version, std::string(portal_rules), 7, std::move(state), {}};
            return storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        };
        const auto initial = saved(std::move(scene));
        Host h(version, portal_rules, &initial.state, 1, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const auto original = h.selected({h.packet("add_entity")});
        require(original.size() == 1, "still a zombie on the final countdown turn");
        const int old = protocol::open_packet(original.front())->fields.varint().value();
        h.tick();
        const auto& events = h.engine->events();
        const auto converted = std::ranges::find(events, TraceKind::drowned_conversion, &TraceRecord::kind);
        require(converted != events.end() && converted->a == 1 && converted->b == 2 && converted->c == burning,
                "the conversion identifies both creatures and the transient fire flag");
        const auto body = h.engine->entity(level, {2});
        require(body && body->kind == EntityKind::drowned && !body->drowned().activity.arrow_fire &&
                !h.engine->entity(level, {1}), "only the replacement survives");
        const protocol::Uuid uuid{body->uuid.high, body->uuid.low};
        const auto types = std::vector{h.packet("add_entity"), h.packet("remove_entities"),
                                       h.packet("level_event"), h.packet("set_entity_data")};
        const auto frames = h.selected(types);
        require(!frames.empty(), "conversion published");
        auto birth = protocol::open_packet(frames.front()).value();
        const auto number = birth.fields.varint().value();
        require(birth.id == h.packet("add_entity") && birth.fields.uuid() == uuid && birth.fields.varint() == 36 &&
                number != old && uuid != protocol::Uuid{99, 1}, "the drowned has both a new number and a new UUID");
        const auto gone = once(frames, h.wire.remove_entities({old}));
        const auto event = h.wire.level_event(1040, {converted->pos.x, converted->pos.y, converted->pos.z}, 0);
        require(gone > 0 && gone < once(frames, event), "birth, old removal, then splash event");
        const auto image = [&](int target, bool flame) {
            protocol::Writer writer;
            writer.varint(h.packet("set_entity_data")).varint(target);
            if (flame) writer.u8(0).varint(0).u8(1);
            return writer.u8(9).varint(3).f32(20).u8(255).take();
        };
        require(std::ranges::count(frames, image(number, burning)) == 2,
                "initial and repeated metadata show the same prior fire state");
        const auto cold = saved(h.engine->dump());
        h.tick();
        const auto clear = protocol::Writer{}.varint(h.packet("set_entity_data")).varint(number)
                               .u8(0).varint(0).u8(0).u8(255).take();
        require(std::ranges::count(h.selected(types), clear) == burning, "only a witnessed flame needs clearing");
        Host reopened(version, portal_rules, &cold.state, 1, false, {}, false, 2, false, engine_under_test());
        reopened.join();
        reopened.tick();
        const auto after = reopened.selected(types);
        int tracked = 0;
        for (const auto& bytes : after) {
            auto row = protocol::open_packet(bytes).value();
            if (row.id != h.packet("add_entity")) continue;
            const auto fresh = row.fields.varint().value();
            require(row.fields.uuid() == uuid && row.fields.varint() == 36 &&
                    std::ranges::find(after, image(fresh, true)) == after.end(), "only the persisted body is tracked");
            ++tracked;
        }
        require(tracked == 1 && std::ranges::find(after, event) == after.end(), "cold loading cannot replay conversion");
    }
}

CIRCUIT_TEST("drowned trident use publishes the main hand and aggression together and clears both on losing the target") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto scene = arena(version, true, {.5, 0, 4.5});
        auto& inv = scene.players.emplace_back();
        inv.player = player;
        auto& avatar = inv.avatar.emplace();
        avatar.position = spawn;
        avatar.game_mode = 0;
        auto& mob = scene.level(level).entities.front();
        mob.tick_count = 1;
        mob.drowned().activity.target = player;
        ZombieProfile gear;
        gear.equipment[0] = {items::trident, 1, 23};
        require(mob.drowned().loadout.set(gear), "held spear");
        Host h(version, portal_rules, &scene, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        const auto add = h.packet("add_entity"), data = h.packet("set_entity_data");
        const auto initial = h.selected({add, data});
        const auto found = std::ranges::find_if(initial, [&](const auto& bytes) {
            return protocol::open_packet(bytes)->id == add;
        });
        require(found != initial.end(), "tracked drowned");
        const int id = protocol::open_packet(*found)->fields.varint().value();
        const auto ready = protocol::Writer{}.varint(data).varint(id).u8(8).varint(0).u8(1)
                               .u8(9).varint(3).f32(20).u8(15).varint(0).u8(4).u8(255).take();
        require(std::ranges::count(initial, ready) == 1, "held use precedes health and aggression");
        h.tick();
        const auto update = [&](bool active) {
            return protocol::Writer{}.varint(data).varint(id).u8(8).varint(0).u8(active ? 1 : 0)
                        .u8(15).varint(0).u8(active ? 4 : 0).u8(255).take();
        };
        require(std::ranges::count(h.selected({data}), update(true)) == 0, "unchanged hand");
        h.tick({PlayerMode{player, 1}});
        require(std::ranges::count(h.selected({data}), update(false)) == 1, "both clear in the same frame");
    }
}
} // namespace
} // namespace circuit::test::avatar

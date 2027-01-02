// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/sound_seed.hpp"
#include "avatar_fixture.hpp"
#include "../../src/view/hatching.hpp"
#include "../../src/view/throwable.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::test::avatar {
namespace {
struct Snow : Host {
    net::ConnId witness{};
    std::size_t offset{};
    int owner{};

    Snow(const char* version, std::uint8_t mode = 0, std::string_view rules = portal_rules,
         view::ChunkProjection camera = view::ChunkProjection::current, bool commands = false)
        : Host(version, rules, nullptr, mode, commands, {}, false, 2, false, engine_under_test(),
               std::numeric_limits<std::size_t>::max(), camera) {
        join();
        watch();
        tick();
        const auto login = selected({packet("login")});
        require(login.size() == 1, "one snowball thrower");
        owner = protocol::open_packet(login.front())->fields.i32().value();
        network.receive(witness, play("move_player_pos_rot").f64(-2.5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
    }
    void watch() {
        const auto peer = network.connect(bundle.protocol);
        witness = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(witness, play("accept_teleportation").varint(1).take());
        offset = 0;
    }
    void equip(std::uint8_t slot, ItemStack stack) {
        tick({SetPlayerSlot{player, slot, stack}});
        selected({});
        selected(witness, offset, {});
    }
    void use(int sequence, int hand = 0, float yaw = 0, float pitch = 0) {
        input(play("use_item").varint(hand).varint(sequence).f32(yaw).f32(pitch).take());
    }
    std::vector<Bytes> receipts(bool other) {
        const std::vector types{packet("bundle_delimiter"), packet("sound"), packet("add_entity"),
                                packet("set_entity_data"), packet("set_entity_motion"), packet("move_entity_pos"),
                                packet("container_set_content"), packet("container_set_slot"), packet("block_changed_ack")};
        auto frames = other ? selected(witness, offset, types) : selected(types);
        std::erase_if(frames, [&](const Bytes& bytes) {
            auto p = protocol::open_packet(bytes).value();
            if (p.id != packet("set_entity_data") && p.id != packet("set_entity_motion") &&
                p.id != packet("move_entity_pos")) return false;
            return p.fields.varint().value() <= 2; // Player updates have independent clocks.
        });
        return frames;
    }
};

CIRCUIT_TEST("player snowball receipts preserve both observers, both hands and the projectile stack") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t mode : {0, 1, 2}) {
        Snow h(version, mode);
        const bool off = mode == 2;
        const auto slot = off ? offhand_slot : hotbar_first;
        const bool legacy = h.bundle.protocol == 769;
        const auto kind = legacy ? 945 : 971;
        auto components = mode == 0 ? ComponentPatch{} :
            ComponentPatch::make(h.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        h.equip(slot, {items::snowball, 2, 0, components});
        h.use(9, off, -90, 0);
        h.tick();
        const auto actor = h.receipts(false);
        const auto observer = h.receipts(true);
        const auto& records = h.engine->events();
        const auto sound = std::ranges::find(records, TraceKind::snowball_throw_sound, &TraceRecord::kind);
        require(sound != records.end(), "a committed throw");
        const auto initial = h.engine->appearance(level, {sound->a}).value();
        const auto& shot = *initial.snowball().thrown;
        require(shot.owner == player && initial.velocity.x > 1.45 && initial.velocity.x < 1.55,
                "the use packet supplies the aim");
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound->c));
        const auto number = protocol::open_packet(observer.at(2))->fields.varint().value();
        const auto spawn = h.wire.spawn_entity(number, {initial.uuid.high, initial.uuid.low}, legacy ? 113 : 115,
                                               initial.position, shot.pitch, shot.yaw, 0, h.owner, initial.velocity);
        const auto mark = h.wire.item_metadata(number, {kind, 1, 0, components});
        const auto move = protocol::Writer().varint(h.packet("move_entity_pos")).varint(number)
            .i16(0).i16(0).i16(0).boolean(false).take();
        const Bytes delimiter{std::byte{0}};
        std::vector<Bytes> expected{h.wire.snowball_sound(4, 0, 4, pitch, server::scatter(1)), delimiter, spawn, mark};
        if (legacy) expected.push_back(h.wire.entity_motion(number, initial.velocity));
        expected.push_back(delimiter);
        const auto receipt = expected.size();
        expected.push_back(move);
        expected.push_back(mark);
        require(observer == expected, "throw sound, owner, initial metadata, versioned motion and first tracking update");
        if (mode != 1) {
            auto window = protocol::open_packet(actor.at(receipt)).value();
            require(window.id == h.packet("container_set_content") && window.fields.varint() == 0,
                    "the debit precedes the first movement");
            std::vector<server::WireStack> contents(player_slots);
            contents[slot] = {kind, 1, 0, components};
            expected.insert(expected.begin() + receipt, h.wire.container_content(0, window.fields.varint().value(), contents, {}));
        }
        expected.push_back(h.wire.block_changed_ack(9));
        require(actor == expected && h.engine->player(player)->slots[slot].count == (mode == 1 ? 2 : 1),
                "exact owner window and sequence without another slot or a creative cost");
    }
}

CIRCUIT_TEST("player snowball bursts expose each authorized debit and acknowledge even an exhausted hand") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Snow h(version);
        h.equip(hotbar_first, {items::snowball, 2});
        for (int i = 1; i <= 3; ++i) h.use(i);
        h.tick();
        const auto actors = h.receipts(false);
        const auto watchers = h.receipts(true);
        std::vector<Bytes> shared;
        int count = 0, births = 0, previous = 0;
        for (const auto& bytes : actors) {
            auto p = protocol::open_packet(bytes).value();
            if (p.id == h.packet("add_entity")) ++births;
            if (p.id == h.packet("container_set_content")) {
                require(++count == births && count <= 2 && p.fields.varint() == 0, "one receipt per birth");
                const auto state = p.fields.varint().value();
                require(count == 1 || state == ((previous + 1) & 32767), "one window advance per debit");
                previous = state;
                std::vector<server::WireStack> contents(player_slots);
                if (count == 1) contents[hotbar_first] = {h.item(items::snowball), 1};
                require(bytes == h.wire.container_content(0, state, contents, {}), "the intermediate slot survives");
            } else if (p.id != h.packet("block_changed_ack")) shared.push_back(bytes);
        }
        require(count == 2 && births == count && shared == watchers && actors.size() == watchers.size() + 3 &&
                actors.back() == h.wire.block_changed_ack(3) && h.engine->player(player)->slots[hotbar_first].empty(),
                "two visible shots, two private windows and one acknowledgement");
        h.use(4);
        h.tick();
        require(h.selected({h.packet("sound"), h.packet("add_entity"), h.packet("container_set_content"),
                            h.packet("block_changed_ack")}) == std::vector<Bytes>{h.wire.block_changed_ack(4)},
                "no echo from an empty hand");
    }
}

CIRCUIT_TEST("player snowball throws remain unavailable to spectators and historical sessions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int test : {0, 1, 2}) {
        Snow h(version, test == 0 ? 3 : 0, test == 1 ? player_rules : portal_rules,
               test == 2 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
        h.equip(hotbar_first, {items::snowball, 1});
        h.use(11);
        h.tick();
        require(h.selected({h.packet("add_entity"), h.packet("sound"), h.packet("block_changed_ack")}) ==
                    std::vector<Bytes>{h.wire.block_changed_ack(11)} &&
                h.engine->player(player)->slots[hotbar_first].count == 1, "no projectile or cost");
    }
}

// Recorded on both releases (tools/probe/topics/seen/throws): a thrown body begins with a move by nothing,
// is told again after ten steps and then every ten ticks.
CIRCUIT_TEST("player snowball tracking tells the same move to all viewers every ten ticks") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Snow h(version);
        h.equip(hotbar_first, {items::snowball, 1});
        h.use(4, 0, 0, -60);
        h.tick();
        const auto born = h.engine->appearance(level, {1}).value();
        const auto add = h.selected({h.packet("add_entity")});
        require(add.size() == 1, "the owner initially sees the snowball");
        const auto id = protocol::open_packet(add.front())->fields.varint().value();
        h.selected(h.witness, h.offset, {});
        const auto motion = [&](bool other) {
            const std::vector channels{h.packet("move_entity_pos"), h.packet("move_entity_pos_rot"),
                h.packet("move_entity_rot"), h.packet("set_entity_motion"), h.packet("set_entity_data"),
                h.packet("entity_position_sync")};
            auto frames = other ? h.selected(h.witness, h.offset, channels) : h.selected(channels);
            std::erase_if(frames, [&](const Bytes& b) {
                return protocol::open_packet(b)->fields.varint().value() != id;
            });
            return frames;
        };
        const auto delta = [](double to, double from) {
            return static_cast<std::int16_t>(std::floor(4096 * to + .5) - std::floor(4096 * from + .5));
        };
        auto known = born.position;
        for (int tick = 1; tick <= 19; ++tick) {
            h.tick();
            if (tick != 9 && tick != 19) {
                require(motion(false).empty() && motion(true).empty(), "no movement between two turns");
                continue;
            }
            const auto now = h.engine->entity(level, born.id).value();
            const auto& shot = *now.snowball().thrown;
            require(tick != 9 || std::abs(now.velocity.z / born.velocity.z - std::pow(.99, 10)) < 1e-3, "ten steps with the drag of the air");
            const auto own = motion(false);
            require(own.size() == 2 && own == motion(true) && own[0] == h.wire.entity_motion(id, now.velocity), "one motion and one move");
            if (protocol::open_packet(own[1])->id != h.packet("entity_position_sync")) {
                protocol::Writer w;
                w.varint(h.packet("move_entity_pos_rot")).varint(id).i16(delta(now.position.x, known.x)).i16(delta(now.position.y, known.y))
                    .i16(delta(now.position.z, known.z)).angle(shot.yaw).angle(shot.pitch);
                require(own[1] == w.boolean(false).take(), "the way since the last move");
            } else require(std::abs(now.position.y - known.y) > 7.9, "only a long way is told as a place");
            known = now.position;
        }
    }
}

CIRCUIT_TEST("player snowball subscriptions retain the projectile UUID and resolve the owner for the new viewer") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Snow h(version);
        h.tick({ticket(7, {}, 1)});
        h.equip(hotbar_first, {items::snowball, 1});
        h.use(12, 0, 0, -90);
        h.tick();
        const auto born = h.engine->appearance(level, {1}).value();
        const auto check = [&](bool self, int owner) {
            const std::vector types{h.packet("add_entity"), h.packet("set_entity_data"), h.packet("sound")};
            const auto frames = self ? h.selected(types) : h.selected(h.witness, h.offset, types);
            const auto current = h.engine->entity(level, born.id).value();
            const auto& shot = *current.snowball().thrown;
            int spawns = 0;
            for (const auto& bytes : frames) {
                auto frame = protocol::open_packet(bytes).value();
                require(frame.id != h.packet("sound"), "no launch echo on subscription");
                if (frame.id != h.packet("add_entity")) continue;
                const auto number = frame.fields.varint().value();
                if (bytes != h.wire.spawn_entity(number, {born.uuid.high, born.uuid.low}, h.bundle.protocol == 769 ? 113 : 115,
                                                 current.position, shot.pitch, shot.yaw, 0, owner, current.velocity))
                    continue;
                ++spawns;
                require(std::ranges::count(frames, h.wire.item_metadata(number, {h.item(items::snowball), 1})) == 1,
                        "one complete current stack without a birth repeat");
            }
            require(spawns == 1, "subscription has a current projectile and a viewer-relative owner");
        };
        h.network.leave(h.witness);
        h.tick();
        h.watch();
        h.tick();
        check(false, h.owner);
        h.network.leave(h.id);
        h.tick();
        h.network.leave(h.witness);
        h.tick();
        h.watch();
        h.tick();
        check(false, 0);
        h.read = 0;
        h.join();
        h.tick();
        std::size_t start{};
        const auto login = h.selected(h.id, start, {h.packet("login")});
        require(login.size() == 1, "the owner joined again");
        check(true, protocol::open_packet(login.front())->fields.i32().value());
    }
}

CIRCUIT_TEST("player snowball contact orders the zero-damage response before each shatter and removal") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int target : {0, 1, 2}) {
        Snow h(version);
        const bool animal = target == 1;
        const int count = animal ? 3 : 1;
        int cow = 0;
        if (animal) {
            h.selected({});
            h.tick({SpawnAnimal{AnimalSpecies::cow, {.5, 0, 4.5}}});
            const auto spawns = h.selected({h.packet("add_entity")});
            require(spawns.size() == 1, "one stationary target");
            cow = protocol::open_packet(spawns.front())->fields.varint().value();
        }
        if (!target) h.tick({place({0, 1, 1}, blocks::stone())});
        h.equip(hotbar_first, {items::snowball, static_cast<std::uint8_t>(count)});
        for (int i = 1; i <= count; ++i) h.use(i, 0, target == 2 ? 90 : 0, animal ? 4 : 0);
        int contacts{};
        for (int tick = 0; tick < 5 && contacts < count; ++tick) {
            h.tick();
            for (const auto& e : h.engine->events()) {
                if (e.kind != TraceKind::snowball_hit) continue;
                ++contacts;
                require(static_cast<std::uint32_t>(e.c) == static_cast<std::uint32_t>(target),
                        "the first collision has the intended kind");
            }
        }
        require(contacts == count, "every throw reaches a collision");
        const std::vector types{h.packet("add_entity"), h.packet("damage_event"), h.packet("sound"),
                                h.packet("entity_event"), h.packet("remove_entities"),
                                h.packet("set_entity_motion"), h.packet("set_entity_data")};
        auto actor = h.selected(types);
        auto other = h.selected(h.witness, h.offset, types);
        for (const auto& frames : {actor, other}) {
            std::vector<int> ids;
            std::vector<Bytes> events, impulses;
            int launches{};
            for (const auto& bytes : frames) {
                auto p = protocol::open_packet(bytes).value();
                if (p.id == h.packet("add_entity")) ids.push_back(p.fields.varint().value());
                else if (p.id == h.packet("set_entity_motion") || p.id == h.packet("set_entity_data")) {
                    if (!animal || p.fields.varint() != cow) continue;
                    require(p.id == h.packet("set_entity_motion") && events.size() == 2 + 2 * ids.size(),
                            "no wound metadata and no motion before retirement");
                    impulses.push_back(bytes);
                } else if (p.id == h.packet("sound") && p.fields.varint() == (h.bundle.protocol == 769 ? 1373 : 1414))
                    ++launches;
                else events.push_back(bytes);
            }
            require(static_cast<int>(ids.size()) == count && launches == count,
                    "one bundle and sound per real projectile");
            std::vector<Bytes> expected;
            if (animal) {
                require(events.size() >= 2 && protocol::open_packet(events[1])->id == h.packet("sound") &&
                        impulses.size() == 2 && impulses.front() == impulses.back(),
                        "only the first unprotected contact has a hurt sound and two identical impulses");
                expected.push_back(h.wire.damage_event(cow, 43, h.owner, ids.front()));
                expected.push_back(events[1]);
            }
            for (const auto number : ids) {
                expected.push_back(h.wire.entity_event(number, 3));
                expected.push_back(h.wire.remove_entities({number}));
            }
            require(events == expected, "only an animal gets damage feedback and each burst immediately precedes removal");
        }
        if (animal) require(h.engine->entity(level, {1})->animal_health() == 10, "a zero hit preserved the cow's health");
        if (target == 2) require(h.engine->player({2, 9})->avatar->living.health == 20, "no player damage");
        h.tick();
        for (const auto& frames : {h.selected({h.packet("entity_event"), h.packet("remove_entities")}),
                                  h.selected(h.witness, h.offset, {h.packet("entity_event"), h.packet("remove_entities")})})
            require(frames.empty(), "retired objects never burst twice");
    }
}

CIRCUIT_TEST("player egg and snowball uses debit the right hand in the order of the observed launches") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Snow h(version);
        const bool legacy = h.bundle.protocol == 769;
        const auto components = ComponentPatch::make(h.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        h.equip(hotbar_first, {items::egg, 2, 0, components});
        h.equip(offhand_slot, {items::snowball, 1});
        h.use(1); h.use(2, 1); h.use(3); h.use(4);
        h.tick();
        const auto actor = h.receipts(false);
        const auto viewer = h.receipts(true);
        std::vector<Bytes> shared, moves;
        std::vector<server::WireStack> slots(player_slots);
        slots[hotbar_first] = {legacy ? 960 : 986, 2, 0, components};
        slots[offhand_slot] = {legacy ? 945 : 971, 1};
        const Bytes delimiter{std::byte{0}};
        int n = 0, state = -1;
        for (const auto& e : h.engine->events()) {
            if (e.kind != TraceKind::egg_throw_sound && e.kind != TraceKind::snowball_throw_sound) continue;
            const bool egg = e.kind == TraceKind::egg_throw_sound;
            require(n < 3 && egg == (n != 1), "two eggs and one snowball alternate");
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c));
            shared.push_back(egg ? h.wire.egg_sound(4, 0, 4, pitch, server::scatter(n + 1)) : h.wire.snowball_sound(4, 0, 4, pitch, server::scatter(n + 1)));
            shared.push_back(delimiter);
            const auto id = protocol::open_packet(viewer.at(shared.size()))->fields.varint().value();
            const auto ball = h.engine->appearance(level, {e.a}).value();
            const auto& thrown = egg ? *ball.egg().thrown : *ball.snowball().thrown;
            require(thrown.owner == player, "both stacks preserve the same shooter");
            shared.push_back(h.wire.spawn_entity(id, {ball.uuid.high, ball.uuid.low}, egg ? 37 : legacy ? 113 : 115,
                                                 ball.position, thrown.pitch, thrown.yaw, 0, h.owner, ball.velocity));
            auto& stack = slots[egg ? hotbar_first : offhand_slot];
            auto display = stack;
            display.count = 1;
            const auto meta = h.wire.item_metadata(id, display);
            shared.push_back(meta);
            if (legacy) shared.push_back(h.wire.entity_motion(id, ball.velocity));
            shared.push_back(delimiter);
            moves.push_back(protocol::Writer().varint(h.packet("move_entity_pos")).varint(id)
                .i16(0).i16(0).i16(0).boolean(false).take());
            moves.push_back(meta);
            if (--stack.count == 0) stack = {};
            const auto& window = actor.at(shared.size() + n);
            auto packet = protocol::open_packet(window).value();
            require(packet.id == h.packet("container_set_content") && packet.fields.varint() == 0, "private window");
            const auto next = packet.fields.varint().value();
            require((state == -1 || next == ((state + 1) & 32767)) &&
                    window == h.wire.container_content(0, next, slots, {}), "each intermediate debit is visible");
            state = next;
            ++n;
        }
        shared.insert(shared.end(), moves.begin(), moves.end());
        auto public_part = actor;
        std::erase_if(public_part, [&](const Bytes& bytes) {
            const auto id = protocol::open_packet(bytes)->id;
            return id == h.packet("container_set_content") || id == h.packet("block_changed_ack");
        });
        require(n == 3 && shared == viewer && public_part == shared && actor.size() == shared.size() + 4 &&
                actor.back() == h.wire.block_changed_ack(4), "one exhausted attempt and no extra visible use");
        const auto inv = h.engine->player(player).value();
        require(inv.slots[hotbar_first].empty() && inv.slots[offhand_slot].empty(), "both hands exhausted");
    }
}

CIRCUIT_TEST("player egg displays distinguish variants and leave spectators and old rules unchanged") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int test : {0, 1, 2, 3, 4}) {
        Snow h(version, test == 0 ? 3 : test == 3 ? 2 : 1, test == 1 ? player_rules : portal_rules,
               test == 2 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
        const bool modern = h.bundle.protocol == 772;
        const auto item = modern && test >= 3 ? (test == 3 ? items::blue_egg : items::brown_egg) : items::egg;
        h.equip(offhand_slot, {item, 1});
        h.use(2, 1, -90);
        h.tick();
        if (test < 3) {
            require(h.selected({h.packet("add_entity"), h.packet("sound"), h.packet("block_changed_ack")}) ==
                        std::vector<Bytes>{h.wire.block_changed_ack(2)} &&
                    h.engine->player(player)->slots[offhand_slot].count == 1, "no projectile or cost");
            continue;
        }
        const auto frames = h.receipts(true);
        const auto born = h.engine->appearance(level, {1}).value();
        const auto& use = *born.egg().thrown;
        const auto n = protocol::open_packet(frames.at(2))->fields.varint().value();
        const auto kind = modern ? (test == 3 ? 987 : 988) : 960;
        require(born.velocity.x > 1.45 && born.velocity.x < 1.55 && use.owner == player &&
                (modern ? use.projectile.item == item && use.projectile.count == 1 : use.projectile.empty()),
                "offhand aim and item identity");
        require(std::ranges::count(frames, h.wire.item_metadata(n, {kind, 1})) == 2 &&
                h.engine->player(player)->slots[offhand_slot].count == (test == 3 ? 0 : 1),
                "the stack survives both copies, only adventure consumes it");
    }
}

CIRCUIT_TEST("player egg hatches link one or four distinct chicks to a single impact") {
    using enum TraceKind;
    for (auto count : {1u, 4u}) {
        std::vector<TraceRecord> group;
        const auto append = [&](TraceKind event, std::uint64_t id, std::uint64_t b = 0, std::uint64_t c = 0) {
            const auto seq = static_cast<std::uint32_t>(group.size() + 3);
            group.push_back({{28, Phase::entities, 44, seq}, event, {0, -60, 0}, id, b, c, level});
        };
        append(egg_hatched, 44, count);
        for (auto i = 0u; i < count; ++i) {
            append(entity_spawned, 80 + i, 0, std::to_underlying(gameplay::EntityKind::chicken));
            append(entity_spawn_position, 0);
            append(entity_spawn_velocity, 0);
        }
        append(egg_hit, 44, 0, 1);
        for (int protocol : {769, 772})
            require(view::hatch_impact(group, protocol) == group.size() - 1, "all chicks precede the burst");
        const auto invalid = [](auto changed, int protocol = 772) {
            try { (void)view::hatch_impact(changed, protocol); }
            catch (const std::logic_error&) { return; }
            require(false, "malformed hatch accepted");
        };
        auto changed = group;
        changed.front().b = 2; invalid(changed);
        changed = group; changed.front().c = 1; invalid(changed, 769);
        require(view::hatch_impact(changed, 772) == changed.size() - 1, "modern variant");
        changed = group; changed.front().c = 3; invalid(changed);
        changed = group; ++changed[2].key.seq; invalid(changed);
        changed = group; ++changed[2].key.root; invalid(changed);
        changed = group; changed[3].dimension = DimensionId::the_nether; invalid(changed);
        changed = group; changed[1].c = std::to_underlying(gameplay::EntityKind::pig); invalid(changed);
        changed = group; changed[1].a = 44; invalid(changed);
        if (count == 4) {
            changed = group; changed[4].a = changed[1].a; invalid(changed);
        }
        changed = group; changed.back().kind = snowball_hit; invalid(changed);
        changed = group; ++changed.back().a; invalid(changed);
        changed = group; ++changed.back().pos.x; invalid(changed);
        changed = group; changed.pop_back(); invalid(changed);
    }
}

CIRCUIT_TEST("player egg flights introduce each chick before the shell breaks and repeat only its own variant") {
    // After six velocity draws and the launch pitch, stream 3 hatches four
    // chicks while stream 14 hatches one. These commands use the real queue.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int group : {1, 4}) {
        Snow h(version);
        const bool modern = h.bundle.protocol == 772;
        const auto kind = !modern ? items::egg : group == 4 ? items::brown_egg : items::blue_egg;
        h.tick({place({0, 1, 1}, blocks::stone())});
        h.equip(hotbar_first, {kind, 1});
        h.tick({PlayerEgg{player, hotbar_first, 0, 0, group == 4 ? 3u : 14u}});
        const auto& launch = h.engine->events();
        const auto event = std::ranges::find(launch, TraceKind::egg_throw_sound, &TraceRecord::kind);
        require(event != launch.end(), "one real launch");
        const auto egg = h.engine->appearance(level, {event->a}).value();
        const auto& shot = *egg.egg().thrown;
        std::vector<gameplay::Entity> chicks;
        for (int n = 0; n < 3; ++n) {
            const auto& records = h.engine->events();
            auto it = std::ranges::find(records, TraceKind::egg_hatched, &TraceRecord::kind);
            if (it == records.end()) { h.tick(); continue; }
            require(it->b == static_cast<unsigned>(group) && it->c == (!modern ? 0u : group == 4 ? 1u : 2u),
                    "one family with the thrown variant");
            for (int j = 0; j < group; ++j)
                chicks.push_back(h.engine->appearance(level, {(it + 1 + 3 * j)->a}).value());
            break;
        }
        require(std::ssize(chicks) == group, "the seeds actually produced both family sizes");
        const std::vector types{h.packet("add_entity"), h.packet("set_entity_data"), h.packet("entity_event"),
                                h.packet("remove_entities")};
        for (const auto& frames : {h.selected(types), h.selected(h.witness, h.offset, types)}) {
            std::vector<int> ids;
            std::vector<Bytes> actual, repeated;
            for (const auto& bytes : frames) {
                auto p = protocol::open_packet(bytes).value();
                if (p.id == h.packet("add_entity")) {
                    const int id = p.fields.varint().value();
                    require(std::ranges::find(ids, id) == ids.end(), "distinct eggs and chicks");
                    ids.push_back(id);
                }
                if (p.id == h.packet("set_entity_data") &&
                    p.fields.varint().value() <= 2) continue;
                actual.push_back(bytes);
            }
            require(std::ssize(ids) == group + 1 && !actual.empty(), "one egg followed by all chicks");
            const auto item = h.wire.item_metadata(ids.front(), {h.item(kind), 1});
            std::vector<Bytes> expected{h.wire.spawn_entity(ids.front(), {egg.uuid.high, egg.uuid.low}, 37,
                                            egg.position, shot.pitch, shot.yaw, 0, h.owner, egg.velocity), item, item};
            for (int j = 0; j < group; ++j) {
                const auto& chick = chicks[j];
                const auto number = ids[j + 1];
                expected.push_back(h.wire.spawn_entity(number, {chick.uuid.high, chick.uuid.low}, 25, chick.position,
                                                       0, chick.animal().activity.yaw, 0, 0, chick.velocity));
                protocol::Writer data;
                data.varint(h.packet("set_entity_data")).varint(number).u8(9).varint(3).f32(4)
                    .u8(16).varint(8).boolean(true);
                if (modern) data.u8(17).varint(28).varint(group == 4 ? 2 : 0);
                repeated.push_back(data.u8(0xff).take());
                expected.push_back(repeated.back());
            }
            expected.push_back(h.wire.entity_event(ids.front(), 3));
            expected.push_back(h.wire.remove_entities({ids.front()}));
            require(actual.size() == expected.size() + repeated.size() &&
                    std::ranges::equal(std::span{actual}.first(expected.size()), expected),
                    "egg and all births precede shell retirement");
            // The observed order among different chickens can vary.
            for (const auto& data : repeated)
                require(std::ranges::count(std::span{actual}.subspan(expected.size()), data) == 1,
                        "one metadata repeat per chick follows retirement");
        }
    }
}

CIRCUIT_TEST("player egg volleys deliver the second contact around the first chick's movement and metadata") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (double start : {.5, .25}) {
        Snow h(version);
        if (start != .5)
            h.input(h.play("move_player_pos_rot").f64(.5).f64(0).f64(start).f32(0).f32(0).u8(1).take());
        h.tick({place({0, 1, 1}, blocks::stone())});
        h.equip(hotbar_first, {h.bundle.protocol == 769 ? items::egg : items::blue_egg, 2});
        const PlayerEgg shot{player, hotbar_first, 0, 0, 14};
        h.tick({shot, shot});
        const auto& records = h.engine->events();
        const auto hit = std::ranges::find(records, TraceKind::animal_snowball_hit, &TraceRecord::kind);
        require(std::ranges::count(records, TraceKind::egg_hatched, &TraceRecord::kind) == 2 &&
                std::ranges::count(records, TraceKind::egg_hit, &TraceRecord::kind) == 2, "two single-egg impacts");
        // On 769 a shot from z=.5 starts inside the first chick's expanded box.
        // At z=.25 both versions cross its near face before reaching the wall.
        if (start == .5 && h.bundle.protocol == 769) {
            require(hit == records.end(), "no entering face from inside the expanded target");
            for (const auto& r : records) {
                if (r.kind == TraceKind::egg_hit)
                    require(static_cast<std::uint32_t>(r.c) == 0 && r.pos == BlockPos{0, 1, 1},
                            "the second shell also breaks on the wall");
            }
            for (const auto& frames : {h.selected({h.packet("damage_event")}),
                                       h.selected(h.witness, h.offset, {h.packet("damage_event")})})
                require(frames.empty(), "neither viewer receives a phantom hit");
            continue;
        }
        require(hit != records.end() && hit + 1 != records.end() && (hit + 1)->kind == TraceKind::egg_hatched,
                "a later egg hit the newly visible chick and produced another");
        const auto target = h.engine->entity(level, {hit->a}).value();
        require(target.animal_health() == 4 && target.animal().hatched && target.animal().snow_contact == 10,
                "the thrown hit leaves full health and starts protection");
        const std::vector types{h.packet("add_entity"), h.packet("entity_event"), h.packet("damage_event"),
                                h.packet("set_entity_motion"), h.packet("move_entity_pos"), h.packet("set_entity_data")};
        for (const auto& frames : {h.selected(types), h.selected(h.witness, h.offset, types)}) {
            std::vector<int> ids;
            for (const auto& bytes : frames) {
                auto p = protocol::open_packet(bytes).value();
                if (p.id == h.packet("add_entity")) ids.push_back(p.fields.varint().value());
            }
            require(ids.size() == 4, "two eggs and two chicks");
            const auto victim = ids[2];
            const auto damage = h.wire.damage_event(victim, 43, h.owner, ids[1]);
            const auto velocity = h.wire.entity_motion(victim, target.velocity);
            const auto zero = protocol::Writer().varint(h.packet("move_entity_pos")).varint(victim)
                .i16(0).i16(0).i16(0).boolean(false).take();
            const auto burst = h.wire.entity_event(ids[1], 3);
            std::vector<Bytes> sequence;
            for (const auto& bytes : frames) {
                auto p = protocol::open_packet(bytes).value();
                if (p.id == h.packet("damage_event") || bytes == burst ||
                    ((p.id == h.packet("set_entity_motion") || p.id == h.packet("set_entity_data") ||
                      p.id == h.packet("move_entity_pos")) && p.fields.varint() == victim))
                    sequence.push_back(bytes);
            }
            protocol::Writer data;
            data.varint(h.packet("set_entity_data")).varint(victim).u8(9).varint(3).f32(4).u8(16).varint(8).boolean(true);
            if (h.bundle.protocol == 772) data.u8(17).varint(28).varint(0);
            const auto born = data.u8(0xff).take();
            require(sequence == std::vector<Bytes>{born, damage, burst, velocity, zero, born, velocity},
                    "the fresh contact surrounds the repeated hatch update with equal impulses");
        }
    }
}

CIRCUIT_TEST("player egg uses wait for transfer confirmation and reach only the thrower's dimension") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto destination : {DimensionId::the_nether, DimensionId::the_end}) {
            Snow h(version, 0, portal_rules, view::ChunkProjection::current, true);
            const bool off = destination == DimensionId::the_end;
            const auto slot = off ? offhand_slot : hotbar_first;
            const auto kind = h.bundle.protocol == 769 ? items::egg : off ? items::blue_egg : items::brown_egg;
            h.equip(slot, {kind, 2});
            h.command(off ? "execute in the_end run tp @s 0.5 1 0.5 0 0" :
                            "execute in the_nether run tp @s 0.5 1 0.5 0 0");
            h.tick();
            const auto* actor = h.sessions.find(h.id);
            require(actor && actor->dimension == destination && actor->awaiting_position,
                    "a real dimension transfer is pending");
            h.use(1, off);
            h.tick();
            require(h.engine->player(player)->slots[slot].count == 2 &&
                    !std::ranges::contains(h.engine->events(), TraceKind::egg_throw_sound, &TraceRecord::kind),
                    "the unconfirmed throw cannot spend or launch");
            h.confirm(2);
            h.tick();
            require(!h.sessions.find(h.id)->awaiting_position, "the destination is acknowledged");
            h.selected({});
            h.selected(h.witness, h.offset, {});
            h.use(2, off);
            h.tick();
            const auto& records = h.engine->events();
            const auto sound = std::ranges::find(records, TraceKind::egg_throw_sound, &TraceRecord::kind);
            require(sound != records.end() && sound->dimension == destination &&
                    h.engine->player(player)->slots[slot].count == 1, "one local launch and debit");
            const auto egg = h.engine->appearance(destination, {sound->a});
            require(egg && egg->kind == gameplay::EntityKind::egg && egg->egg().thrown &&
                    egg->egg().thrown->owner == player && !h.engine->appearance(level, {sound->a}),
                    "the authoritative egg appears only in the new dimension");
            const std::vector effects{h.packet("sound"), h.packet("add_entity"), h.packet("block_changed_ack")};
            const auto local = h.selected(effects);
            require(local.size() == 3 && protocol::open_packet(local.front())->id == h.packet("sound") &&
                    protocol::open_packet(local[1])->id == h.packet("add_entity") &&
                    local.back() == h.wire.block_changed_ack(2), "sound, spawn and acknowledgment");
            require(h.selected(h.witness, h.offset, effects).empty(), "other dimensions see no launch");
        }
    }
}

CIRCUIT_TEST("player experience bottles project the launch and preserve a single custom item in both hands") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t mode : {0, 1, 2}) {
        Snow h(version, mode);
        const auto off = mode == 2;
        const auto slot = off ? offhand_slot : hotbar_first;
        const auto legacy = h.bundle.protocol == 769;
        const auto kind = legacy ? 1138 : 1167;
        const auto patch = mode == 0 ? ComponentPatch{} :
            ComponentPatch::make(h.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        h.equip(slot, {items::experience_bottle, 2, 0, patch});
        h.use(9, off, -90, 0);
        h.tick();
        const auto& records = h.engine->events();
        const auto sound = std::ranges::find(records, TraceKind::bottle_throw_sound, &TraceRecord::kind);
        require(sound != records.end(), "bottle launch");
        const auto bottle = h.engine->appearance(level, {sound->a}).value();
        const auto& shot = bottle.experience_bottle().thrown.value();
        require(shot.owner == player && bottle.velocity.x > .64 && bottle.velocity.x < .69 &&
                bottle.velocity.y > .21 && bottle.velocity.y < .25, "the hand aims along positive X with a lift");
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound->c));
        const auto actor = h.receipts(false);
        const auto viewer = h.receipts(true);
        const auto id = protocol::open_packet(viewer.at(2))->fields.varint().value();
        const auto add = h.wire.spawn_entity(id, {bottle.uuid.high, bottle.uuid.low}, 46, bottle.position,
                                             shot.pitch, shot.yaw, 0, h.owner, bottle.velocity);
        const auto data = h.wire.item_metadata(id, {kind, 1, 0, patch});
        const Bytes delimiter{std::byte{0}};
        std::vector<Bytes> expected{h.wire.bottle_sound(4, 0, 4, pitch, server::scatter(1)), delimiter, add, data};
        if (legacy) expected.push_back(h.wire.entity_motion(id, bottle.velocity));
        expected.push_back(delimiter);
        const auto receipt = expected.size();
        expected.push_back(protocol::Writer().varint(h.packet("move_entity_pos")).varint(id)
            .i16(0).i16(0).i16(0).boolean(false).take());
        expected.push_back(data);
        require(viewer == expected, "one versioned spawn bundle precedes the first movement and metadata repeat");
        if (mode != 1) {
            auto window = protocol::open_packet(actor.at(receipt)).value();
            require(window.id == h.packet("container_set_content") && window.fields.varint() == 0, "private inventory");
            std::vector<server::WireStack> contents(player_slots);
            contents[slot] = {kind, 1, 0, patch};
            expected.insert(expected.begin() + receipt, h.wire.container_content(0, window.fields.varint().value(), contents, {}));
        }
        expected.push_back(h.wire.block_changed_ack(9));
        require(actor == expected && h.engine->player(player)->slots[slot].count == (mode == 1 ? 2 : 1),
                "only paid throws receive the updated window");
    }
}

CIRCUIT_TEST("bottle throws consume only available items and stay gated by mode, rules and projection") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int test : {0, 1, 2, 3}) {
        Snow h(version, test == 1 ? 3 : 0, test == 2 ? player_rules : portal_rules,
               test == 3 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
        h.equip(hotbar_first, {items::experience_bottle, 2});
        for (int i = 1; i <= 3; ++i) h.use(i);
        h.tick();
        const std::vector types{h.packet("add_entity"), h.packet("sound"), h.packet("container_set_content"),
                                h.packet("block_changed_ack")};
        const auto actor = h.selected(types);
        const auto viewer = h.selected(h.witness, h.offset, types);
        if (test) {
            std::vector<Bytes> acknowledgements;
            // The original projection acknowledges each individual use.
            if (test == 3) acknowledgements = {h.wire.block_changed_ack(1), h.wire.block_changed_ack(2)};
            acknowledgements.push_back(h.wire.block_changed_ack(3));
            require(actor == acknowledgements && viewer.empty() &&
                    h.engine->player(player)->slots[hotbar_first].count == 2, "no bottle, sound or cost");
            continue;
        }
        require(actor.size() == 7 && viewer.size() == 4 && actor.back() == h.wire.block_changed_ack(3) &&
                h.engine->player(player)->slots[hotbar_first].empty(), "two shots and one final acknowledgement");
        for (int j = 0; j < 2; ++j) {
            const auto window = protocol::open_packet(actor.at(3 * j + 2)).value();
            require(actor[3 * j] == viewer[2 * j] && actor[3 * j + 1] == viewer[2 * j + 1] &&
                    window.id == h.packet("container_set_content"), "the actor receives a window after each spawn");
        }
        h.use(4);
        h.tick();
        require(h.selected(types) == std::vector<Bytes>{h.wire.block_changed_ack(4)}, "an empty hand has no cost");
    }
}

CIRCUIT_TEST("only complete new orb appearances are attached to an experience bottle impact") {
    using enum TraceKind;
    std::vector<TraceRecord> events;
    std::uint32_t seq = 4;
    const auto append = [&](TraceKind kind, std::uint64_t a, std::uint64_t b = 0, std::uint64_t c = 0) {
        events.push_back({{28, Phase::entities, 44, seq++}, kind, {0, 1, 1}, a, b, c, level});
    };
    append(bottle_hit, 44, 11, 1);
    require(view::bottle_awards(events) == 1, "all three values can merge");
    ++seq; // The seven-point value merged.
    for (auto value : {3, 1}) {
        ++seq; // The draw for this value did not find a match.
        append(entity_spawned, 80 + value, (std::uint64_t{1} << 32) | value, std::to_underlying(gameplay::EntityKind::experience_orb));
        append(entity_spawn_position, 0);
        append(entity_spawn_velocity, 0);
    }
    append(entity_removed, 44);
    require(view::bottle_awards(events) == 7, "the seven-point value merged");
    const auto invalid = [](const auto& changed) {
        try { (void)view::bottle_awards(changed); }
        catch (const std::logic_error&) { return; }
        require(false, "malformed bottle reward accepted");
    };
    auto changed = events;
    changed[0].a = 0; invalid(changed);
    changed = events; changed[0].c = 3; invalid(changed);
    changed = events; changed[0].b = 10; invalid(changed);
    changed = events; ++changed[2].key.root; invalid(changed);
    changed = events; ++changed[2].key.seq; invalid(changed);
    changed = events; changed[1].dimension = DimensionId::the_end; invalid(changed);
    changed = events; changed[1].c = std::to_underlying(gameplay::EntityKind::chicken); invalid(changed);
    changed = events; changed[1].a = changed[4].a; invalid(changed);
    changed = events; changed[1].b = 3; invalid(changed);
    changed = events; --changed[1].b; invalid(changed);
    changed = events; --changed[1].key.seq; invalid(changed);
    changed = events; ++changed[4].key.seq; invalid(changed);
    changed = events; changed.resize(6); invalid(changed);
}

CIRCUIT_TEST("an experience bottle splashes before the new orb bundles and leaves without a shatter status") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Snow h(version);
        const auto modern = h.bundle.protocol == 772;
        h.tick({place({0, 1, 3}, blocks::stone())});
        h.equip(hotbar_first, {items::experience_bottle, 1});
        h.use(3);
        h.tick();
        const auto launch = h.selected({h.packet("add_entity")});
        require(launch.size() == 1 && h.selected(h.witness, h.offset, {h.packet("add_entity")}) == launch,
                "both peers saw the bottle before impact");
        const auto bottle = protocol::open_packet(launch.front())->fields.varint().value();
        for (int i = 0; i < 8; ++i) {
            if (std::ranges::contains(h.engine->events(), TraceKind::bottle_hit, &TraceRecord::kind)) break;
            h.tick();
        }
        const auto& events = h.engine->events();
        const auto hit = std::ranges::find(events, TraceKind::bottle_hit, &TraceRecord::kind);
        require(hit != events.end() && hit->pos == BlockPos{0, 1, 3} && !hit->c && hit->b >= 3 && hit->b <= 11,
                "the wall was reached with a positive award");
        const auto length = view::bottle_awards(std::span{hit, events.end()});
        require(length > 1, "the first bottle has no existing orb to merge with");
        const auto effect = h.wire.level_event(2002, {0, 1, 3}, -13083194);
        const Bytes delimiter{std::byte{0}};
        const auto orb_packet = h.packet(modern ? "add_entity" : "add_experience_orb");
        const std::vector types{h.packet("level_event"), h.packet("bundle_delimiter"), h.packet("entity_event"),
                                orb_packet, h.packet("set_entity_motion"), h.packet("set_entity_data"),
                                h.packet("remove_entities"), h.packet("move_entity_pos"), h.packet("damage_event")};
        for (const auto& frames : {h.selected(types), h.selected(h.witness, h.offset, types)}) {
            const auto start = std::ranges::find(frames, effect);
            require(start != frames.end() && std::ranges::count(frames, effect) == 1 &&
                    !std::ranges::contains(frames, h.wire.entity_event(bottle, 3)), "one splash and no shatter status");
            auto index = static_cast<std::size_t>(start - frames.begin()) + 1;
            std::vector<Bytes> repeats;
            for (std::size_t i = 1; i < length; i += 3) {
                const auto& birth = hit[i];
                const auto& motion = hit[i + 2];
                const Vec3 speed{bits_double(motion.a), bits_double(motion.b), bits_double(motion.c)};
                const auto orb = h.engine->appearance(level, {birth.a}).value();
                const auto at = orb.position;
                const auto value = orb.orb().experience;
                require(at.z == (modern ? 2.75 : 3.) && gameplay::entity_payload(orb) == birth.b && speed != Vec3{},
                        "versioned position and launch velocity");
                require(frames.at(index++) == delimiter, "orb bundle start");
                const auto& packet = frames.at(index++);
                auto add = protocol::open_packet(packet).value();
                const auto id = add.fields.varint().value();
                require(add.id == orb_packet && id != bottle, "new orb identity");
                repeats.push_back(protocol::Writer().varint(h.packet("move_entity_pos")).varint(id)
                    .i16(0).i16(0).i16(0).boolean(false).take());
                if (modern) {
                    const auto part = [](double v) { return static_cast<std::int16_t>(v * 8000); };
                    require(add.fields.uuid() == protocol::Uuid{orb.uuid.high, orb.uuid.low} && add.fields.varint() == 47 &&
                            add.fields.f64() == at.x && add.fields.f64() == at.y && add.fields.f64() == at.z &&
                            add.fields.u8() == 0 && add.fields.u8().has_value() && add.fields.u8() == 0 &&
                            add.fields.varint() == 0 && add.fields.i16() == part(speed.x) &&
                            add.fields.i16() == part(speed.y) && add.fields.i16() == part(speed.z) && !add.fields.remaining(),
                            "the modern appearance includes the impulse");
                    repeats.push_back(h.wire.orb_metadata(id, value));
                    require(frames.at(index++) == repeats.back(), "modern orb value");
                } else {
                    require(packet == h.wire.experience_orb(id, {}, 0, at, value) &&
                            frames.at(index++) == h.wire.entity_motion(id, speed), "legacy value then separate impulse");
                }
                require(frames.at(index++) == delimiter, "orb bundle end");
            }
            require(frames.at(index++) == h.wire.remove_entities({bottle}), "the bottle retires after its rewards");
            for (const auto& data : repeats)
                require(std::ranges::count(std::span{frames}.subspan(index), data) == 1,
                        "one initial movement and versioned metadata per surviving orb");
        }
    }
}

CIRCUIT_TEST("ownerless thrown items display no shooter and cannot teleport the nearest player") {
    struct Sample { EntityKind kind; std::uint16_t item; int type; };
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host terrain(version, portal_rules);
        terrain.tick({ticket(7, {}, 1)});
        const bool legacy = terrain.bundle.protocol == 769;
        const auto patch = ComponentPatch::make(terrain.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        for (const auto sample : {Sample{EntityKind::snowball, items::snowball, legacy ? 113 : 115},
                                  Sample{EntityKind::egg, items::egg, 37},
                                  Sample{EntityKind::experience_bottle, items::experience_bottle, 46},
                                  Sample{EntityKind::ender_pearl, items::ender_pearl, 42}}) {
            for (const bool animal : {false, true}) {
                auto state = terrain.engine->dump();
                auto& actors = state.level(level).entities;
                const double x = animal ? 3.5 : .5;
                if (animal) {
                    auto& cow = actors.emplace_back(EntityKind::cow);
                    cow.assign_spawn_id({state.next_entity_id++});
                    cow.uuid = {55, cow.id.value};
                    cow.position = {x, 0, .5};
                    cow.animal().no_gravity = cow.animal().timers.no_ai = true;
                }
                auto& body = actors.emplace_back(sample.kind);
                const EntityId id{state.next_entity_id++};
                body.assign_spawn_id(id);
                body.uuid = {55, id.value};
                body.position = {x, .7, 5.5};
                body.velocity.z = -1.5;
                body.seeded = true;
                body.own_random = 0x12345678ULL;
                SnowballThrow launch{};
                launch.ownerless = true;
                launch.projectile = {sample.item, 1, 0, patch};
                const bool pearl = sample.kind == EntityKind::ender_pearl;
                const bool bottle = sample.kind == EntityKind::experience_bottle;
                if (pearl) body.ender_pearl().thrown = launch;
                else if (bottle) body.experience_bottle().thrown = launch;
                else if (sample.kind == EntityKind::egg) body.egg().thrown = launch;
                else body.snowball().thrown = launch;

                Host h(version, portal_rules, &state, 0, false, {}, false, 2, false, engine_under_test());
                h.join();
                h.tick();
                const auto current = h.engine->entity(level, id);
                require(current && view::player_throw(*current), "restored throw in flight");
                const auto& shot = *view::player_throw(*current);
                const auto birth = h.packet("add_entity");
                const auto frames = h.selected({birth, h.packet("set_entity_data")});
                int number{}, target{};
                for (const auto& bytes : frames) {
                    auto packet = protocol::open_packet(bytes).value();
                    if (packet.id != birth) continue;
                    const auto n = packet.fields.varint().value();
                    if (bytes == h.wire.spawn_entity(n, {55, id.value}, sample.type, current->position, shot.pitch,
                                                    shot.yaw, 0, 0, current->velocity)) number = n;
                    else target = n;
                }
                const auto item = h.wire.item_metadata(number, {h.item(sample.item), 1, 0, patch});
                require(number && bool(target) == animal && std::ranges::count(frames, item) == 1,
                        "no implicit shooter, one copy of the carried components");

                for (int step = 0; step < 5 && h.engine->entity(level, id); ++step) {
                    h.tick();
                    const auto& records = h.engine->events();
                    require(std::ranges::find(records, TraceKind::pearl_arrival, &TraceRecord::kind) == records.end(),
                            "no destination without an owner");
                }
                require(!h.engine->entity(level, id) && h.engine->player(player)->avatar->living.health == 20 &&
                        h.sessions.find(h.id)->position == spawn, "retired without displacing a bystander");
                if (pearl) for (const auto& ticket : h.engine->dump().tickets)
                    require(ticket.type != TicketType::ender_pearl, "an unowned pearl never holds the level");

                const auto world = h.packet("level_event");
                auto effects = h.selected({h.packet("entity_event"), h.packet("damage_event"), h.packet("remove_entities"),
                                           world, h.packet("level_particles")});
                std::vector<Bytes> expected;
                if (bottle) {
                    require(!effects.empty() && protocol::open_packet(effects.front())->id == world &&
                            protocol::open_packet(effects.front())->fields.i32() == 2002, "a single bottle effect");
                    expected.push_back(effects.front());
                } else {
                    if (animal) expected.push_back(h.wire.damage_event(target, 43, -1, number));
                    if (!pearl) expected.push_back(h.wire.entity_event(number, 3));
                }
                expected.push_back(h.wire.remove_entities({number}));
                require(effects == expected, "the direct projectile remains visible until the impact finishes");
            }
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

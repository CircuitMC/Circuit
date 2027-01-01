// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/sound_seed.hpp"
#include "avatar_fixture.hpp"
#include "../../src/view/throwable.hpp"
#include "../support/engine_under_test.hpp"
#include <algorithm>
#include <bit>

namespace circuit::test::avatar {
namespace {
struct Pearl : Host {
    explicit Pearl(const char* version, std::uint8_t mode = 0, std::string_view rules = portal_rules,
                   view::ChunkProjection projection = view::ChunkProjection::current)
        : Host(version, rules, nullptr, mode, true, {}, false, 2, false, engine_under_test(),
               std::numeric_limits<std::size_t>::max(), projection) {
        join();
        tick();
    }
    void equip(std::uint8_t slot, ItemStack item) {
        tick({SetPlayerSlot{player, slot, item}});
        selected({});
    }
    void use(int sequence, int hand = 0, float pitch = -90) {
        input(play("use_item").varint(hand).varint(sequence).f32(0).f32(pitch).take());
    }
    std::vector<Bytes> replies() {
        return selected({packet("cooldown"), packet("sound"), packet("block_changed_ack"), packet("add_entity")});
    }
};

CIRCUIT_TEST("ender pearls share the first acknowledged use across hands and count twenty player turns") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool frozen : {false, true}) {
        Pearl h(version, frozen ? 1 : 0);
        const auto patch = ComponentPatch::make(h.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        h.equip(hotbar_first, {items::ender_pearl, 2, 0, patch});
        h.equip(offhand_slot, {items::ender_pearl, 2});
        h.use(1); h.use(2, 1); h.use(3);
        h.tick();
        const auto& events = h.engine->events();
        const auto sound = std::ranges::find(events, TraceKind::pearl_throw_sound, &TraceRecord::kind);
        require(sound != events.end() && std::ranges::count(events, TraceKind::pearl_throw_sound,
                &TraceRecord::kind) == 1, "one committed launch");
        const auto pearl = h.engine->appearance(level, {sound->a}).value();
        const auto& shot = pearl.ender_pearl().thrown.value();
        require(shot.owner == player && pearl.velocity.y > 1.45, "owner and launch direction");
        const auto left = h.engine->player(player).value();
        require(left.slots[hotbar_first].count == (frozen ? 2 : 1) && left.slots[offhand_slot].count == 2,
                "only the successful survival launch costs an item");
        auto frames = h.selected({h.packet("sound"), h.packet("add_entity"), h.packet("set_entity_data"),
                                  h.packet("cooldown"), h.packet("container_set_content"), h.packet("block_changed_ack")});
        const auto id = protocol::open_packet(frames.at(1))->fields.varint().value();
        const auto kind = h.bundle.protocol == 769 ? 1042 : 1070;
        const auto data = h.wire.item_metadata(id, {kind, 1, 0, patch});
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound->c));
        const auto add = h.wire.spawn_entity(id, {pearl.uuid.high, pearl.uuid.low}, 42, pearl.position,
                                             shot.pitch, shot.yaw, 0, h.sessions.find(h.id)->number, pearl.velocity);
        const auto wait = h.wire.cooldown("minecraft:ender_pearl", 20);
        std::vector<Bytes> expected{h.wire.pearl_sound(4, 0, 4, pitch, 0), add, data, wait};
        if (!frozen) {
            auto window = protocol::open_packet(frames.at(4)).value();
            require(window.id == h.packet("container_set_content") && window.fields.varint() == 0,
                    "the private debit follows the cooldown");
            std::vector<server::WireStack> slots(player_slots);
            slots[hotbar_first] = {kind, 1, 0, patch};
            slots[offhand_slot] = {kind, 2};
            expected.push_back(h.wire.container_content(0, window.fields.varint().value(), slots, {}));
        }
        expected.push_back(data);
        expected.push_back(h.wire.block_changed_ack(3));
        require(frames == expected, "one initial cooldown and the highest acknowledgement in the batch");

        const auto time = h.engine->time();
        if (frozen) h.sessions.ticking({5, true, 0}, view::Sessions::TickNotice::none, h.out);
        for (int turn = 2; turn <= 20; ++turn) {
            h.use(turn + 2, 1);
            if (frozen) {
                h.sessions.process(h.network, h.out, *h.engine);
                h.sessions.publish(*h.engine, h.out);
                h.out.flush();
            } else h.tick();
            std::vector<Bytes> reply{h.wire.block_changed_ack(turn + 2)};
            if (turn == 20) reply.push_back(h.wire.cooldown("minecraft:ender_pearl", 0));
            require(h.replies() == reply, "blocked requests never restart the player clock");
        }
        require(h.engine->time() == time + (frozen ? 0 : 19), "world and player clocks are distinct");
        if (frozen) h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, h.out);
        h.use(23, 1);
        h.tick();
        const auto again = h.replies();
        require(again.size() == 4 && again[2] == wait && again.back() == h.wire.block_changed_ack(23) &&
                h.engine->player(player)->slots[offhand_slot].count == (frozen ? 2 : 1),
                "the other hand can launch on the twenty-first player turn");
    }
}

CIRCUIT_TEST("a rejected ender pearl admission releases both hands without starting a cooldown") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Pearl h(version, 2);
        h.equip(hotbar_first, {items::ender_pearl, 2});
        h.equip(offhand_slot, {items::ender_pearl, 1});
        h.queue.admit(SetPlayerSlot{player, hotbar_first, {}}).value();
        h.use(1); h.use(2, 1);
        h.tick();
        require(std::ranges::contains(h.engine->events(), TraceKind::command_rejected, &TraceRecord::kind) &&
                h.replies() == std::vector<Bytes>{h.wire.block_changed_ack(2)} &&
                h.engine->player(player)->slots[offhand_slot].count == 1, "the stale launch was rejected");
        h.use(3, 1);
        h.tick();
        const auto accepted = h.replies();
        require(accepted.size() == 4 && accepted[2] == h.wire.cooldown("minecraft:ender_pearl", 20) &&
                accepted.back() == h.wire.block_changed_ack(3) && h.engine->player(player)->slots[offhand_slot].empty(),
                "the valid offhand launch commits on the next turn");
    }
}

CIRCUIT_TEST("ender pearls preserve spectator and historical acknowledgements without a launch") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int test : {0, 1, 2}) {
        Pearl h(version, test == 0 ? 3 : 0, test == 1 ? player_rules : portal_rules,
                test == 2 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
        h.equip(hotbar_first, {items::ender_pearl, 1});
        h.use(8);
        h.tick();
        require(h.replies() == std::vector<Bytes>{h.wire.block_changed_ack(8)} &&
                h.engine->player(player)->slots[hotbar_first].count == 1, "no pearl or cooldown");
    }
}

CIRCUIT_TEST("ender pearl feedback uses the last free position before damage, removal and health") {
    using Sound = server::Wire::PlayerSound;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int test : {0, 1, 2}) {
        const bool creative = test == 2, injury = test == 0;
        Pearl h(version, creative ? 1 : 0);
        h.tick({place({0, 1, 1}, blocks::stone()), SetGameRule{"fallDamage", test == 1 ? 0 : 1}});
        h.equip(hotbar_first, {items::ender_pearl, 2});
        h.use(1, 0, 0);
        h.tick();
        const auto& launch = h.engine->events();
        const auto sound = std::ranges::find(launch, TraceKind::pearl_throw_sound, &TraceRecord::kind);
        require(sound != launch.end(), "one launch facing the wall");
        const auto ball = h.engine->appearance(level, {sound->a}).value();
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound->c));
        auto last = ball.position;
        for (int turn = 0; turn < 3 && h.engine->entity(level, ball.id); ++turn) {
            last = h.engine->entity(level, ball.id)->position;
            h.tick();
        }
        const auto& events = h.engine->events();
        const auto hit = std::ranges::find(events, TraceKind::pearl_hit, &TraceRecord::kind);
        const auto arrival = std::ranges::find(events, TraceKind::pearl_arrival, &TraceRecord::kind);
        require(hit < arrival && arrival != events.end() && hit->a == ball.id.value && hit->pos == BlockPos{0, 1, 1} &&
                view::pearl_owner(&*hit, *arrival) == player && block_of(last) != hit->pos,
                "the impact cell is distinct from the arrival");
        auto* p = h.sessions.find(h.id);
        require(p && p->awaiting_position && p->position == last && h.engine->player(player)->avatar->position == last,
                "commit the last free position");
        const int owner = p->number;
        const auto frames = h.selected({h.packet("player_position"), h.packet("add_entity"), h.packet("damage_event"),
                                        h.packet("sound"), h.packet("remove_entities"), h.packet("entity_event"),
                                        h.packet("set_health"), h.packet("set_entity_motion")});
        std::vector<Bytes> got;
        int projectile{};
        for (const auto& frame : frames) {
            auto packet = protocol::open_packet(frame).value();
            if (packet.id == h.packet("add_entity")) {
                require(!projectile, "only one projectile is announced");
                projectile = packet.fields.varint().value();
            } else if (packet.id != h.packet("set_entity_motion") || packet.fields.varint() == owner)
                got.push_back(frame);
        }
        std::vector<Bytes> expected{h.wire.pearl_sound(4, 0, 4, pitch, 0), h.wire.player_position(2, last, 0, 0, 504)};
        if (injury) expected.push_back(h.wire.damage_event(owner, 8));
        expected.push_back(h.wire.player_sound(Sound::pearl_teleport, last, 1, 1, server::scatter(1)));
        expected.push_back(h.wire.remove_entities({projectile}));
        if (injury) {
            expected.push_back(h.wire.set_health(15, 20, 5));
            expected.push_back(h.wire.entity_motion(owner, {0, -0.0784, 0}));
        }
        require(projectile && got == expected && h.engine->player(player)->avatar->living.health == (injury ? 15 : 20),
                "landing works without a wound in creative or with fallDamage disabled");
        h.confirm(1); h.tick();
        require(h.sessions.find(h.id)->awaiting_position, "a stale login confirmation cannot release the landing");
        h.confirm(2); h.tick();
        require(!h.sessions.find(h.id)->awaiting_position && h.selected({h.packet("player_position")}).empty(),
                "one landing awaits one confirmation");
    }
}

CIRCUIT_TEST("ender pearl return across dimensions replaces the camera and its tickets exactly once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const auto away : {DimensionId::the_nether, DimensionId::the_end}) {
        Pearl h(version);
        h.tick({ticket(7, {}, 0), place({0, 0, 7}, blocks::stone()), place({0, 1, 7}, blocks::stone())});
        h.equip(hotbar_first, {items::ender_pearl, 2});
        h.use(1, 0, 0);
        h.tick();
        const auto& records = h.engine->events();
        const auto sound = std::ranges::find(records, TraceKind::pearl_throw_sound, &TraceRecord::kind);
        require(sound != records.end(), "the pearl is in flight");
        const EntityId ball{sound->a};
        h.command(away == DimensionId::the_end ? "execute in the_end run tp @s 32.5 64 0.5 30 10" :
                                                 "execute in the_nether run tp @s 32.5 64 0.5 30 10");
        h.tick();
        require(h.sessions.find(h.id)->dimension == away && h.sessions.find(h.id)->awaiting_position,
                "the original camera has gone");
        h.confirm(2); h.selected({});
        Vec3 last{};
        for (int turn = 0; turn < 7 && h.engine->entity(level, ball); ++turn) {
            last = h.engine->entity(level, ball)->position;
            h.tick();
        }
        const auto* p = h.sessions.find(h.id);
        const auto avatar = h.engine->player(player)->avatar.value();
        require(p && p->dimension == level && p->position == last && p->awaiting_position &&
                avatar.dimension == level && avatar.position == last && avatar.living.health == 15,
                "the pearl returns the owner to its own level");
        const auto frames = h.selected({h.packet("respawn"), h.packet("player_position"), h.packet("level_event"),
                                        h.packet("damage_event"), h.packet("set_health")});
        require(frames.size() == 4 && protocol::open_packet(frames[0])->id == h.packet("respawn") &&
                frames[1] == h.wire.player_position(3, last, 0, 0, 504) &&
                frames[2] == h.wire.damage_event(p->number, 8) && frames[3] == h.wire.set_health(15, 20, 5),
                "one camera change with no portal effect or duplicate position");
        h.confirm(3); h.tick();
        require(!h.sessions.find(h.id)->awaiting_position, "the final position is confirmed");
        int load{}, simulation{};
        for (const auto& t : h.engine->dump().tickets) {
            if (t.type == TicketType::player_loading) ++load;
            else if (t.type == TicketType::player_simulation) ++simulation;
            else continue;
            require(t.dimension == level && t.center == chunk_of(block_of(last)), "no obsolete camera ticket");
        }
        require(load == 1 && simulation == 1, "exactly one camera pair");
    }
}

CIRCUIT_TEST("ender pearl arrival can follow cursor drops but cannot borrow a different impact") {
    const TraceRecord hit{{5, Phase::entities, 17, 1}, TraceKind::pearl_hit, {0, 1, 7}, 17, player.hi, player.lo};
    const TraceRecord arrival{{5, Phase::entities, 17, 8}, TraceKind::pearl_arrival, {0, 1, 6}};
    require(view::pearl_owner(&hit, arrival) == player, "a noncontiguous pair");
    const auto reject = [&](auto edit) {
        auto record = arrival;
        edit(record);
        try { (void)view::pearl_owner(&hit, record); }
        catch (const std::logic_error&) { return; }
        require(false, "a mismatched arrival must not move the player");
    };
    reject([](auto& r) { ++r.key.tick; });
    reject([](auto& r) { ++r.key.root; });
    reject([](auto& r) { r.key.seq = 1; });
    reject([](auto& r) { ++r.key.level; });
    reject([](auto& r) { r.dimension = DimensionId::the_end; });
}

CIRCUIT_TEST("ender pearl witnesses hear the wound and see the death before the landing and retirement") {
    using Sound = server::Wire::PlayerSound;
    const auto fall = [](const Bytes& frame) {
        constexpr std::string_view key = "death.attack.fall";
        return std::ranges::search(frame, std::as_bytes(std::span{key})).begin() != frame.end();
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool lethal : {false, true}) {
        WorldDump state{};
        state.next_entity_id = 1;
        state.entity_namespace = ns;
        auto& inv = state.players.emplace_back();
        inv.player = player;
        auto& body = inv.avatar.emplace();
        body.position = spawn;
        body.game_mode = 0;
        body.living.health = lethal ? 3 : 20;
        inv.slots[hotbar_first] = {items::ender_pearl, 1};
        Host h(version, portal_rules, &state, 0, true, {}, false, 2, false, engine_under_test());
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.network.receive(bob, h.play("move_player_pos_rot").f64(-2.5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
        h.tick({place({0, 1, 1}, blocks::stone()), SetGameRule{"naturalRegeneration", 0}});
        std::size_t offset{};
        h.selected(bob, offset, {});
        h.selected({});
        h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        h.tick();
        const auto& launch = h.engine->events();
        const auto sound = std::ranges::find(launch, TraceKind::pearl_throw_sound, &TraceRecord::kind);
        require(sound != launch.end(), "the saved hand launched the pearl");
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound->c));
        const auto ball = h.engine->appearance(level, {sound->a}).value();
        for (int turn = 0; turn < 3 && h.engine->entity(level, ball.id); ++turn) h.tick();
        const auto* actor = h.sessions.find(h.id);
        require(actor && actor->awaiting_position && actor->position == ball.position &&
                h.engine->player(player)->avatar->living.dead == lethal, "even a fatal landing changes the camera");
        const auto owner = actor->number;
        const auto types = std::vector{h.packet("sound"), h.packet("add_entity"), h.packet("player_position"),
                                       h.packet("damage_event"), h.packet("player_combat_kill"), h.packet("system_chat"),
                                       h.packet("entity_event"), h.packet("remove_entities"), h.packet("set_health")};
        for (bool witness : {false, true}) {
            const auto frames = witness ? h.selected(bob, offset, types) : h.selected(types);
            std::size_t i{};
            const auto take = [&](int kind) -> const Bytes& {
                require(i < frames.size() && protocol::open_packet(frames[i])->id == kind, "ordered pearl feedback");
                return frames[i++];
            };
            require(take(h.packet("sound")) == h.wire.pearl_sound(4, 0, 4, pitch, server::scatter(1)), "shared throw sound");
            const int id = protocol::open_packet(take(h.packet("add_entity")))->fields.varint().value();
            if (!witness) require(take(h.packet("player_position")) == h.wire.player_position(2, ball.position, 0, 0, 504),
                                  "only the owner gets an absolute position");
            require(take(h.packet("damage_event")) == h.wire.damage_event(owner, 8), "one sourceless pearl wound");
            if (witness)
            {
                // The voice varies by a fifth around its pitch; the seed follows it.
                const auto& pain = take(h.packet("sound"));
                const auto expected = h.wire.player_sound(lethal ? Sound::death : Sound::hurt, ball.position, 1, 1, 0);
                protocol::Reader tail(std::span<const std::byte>(pain).last(12));
                const auto voice = tail.f32().value();
                require(pain.size() == expected.size() && std::ranges::equal(std::span(pain).first(pain.size() - 12), std::span(expected).first(pain.size() - 12)) &&
                        voice > .79f && voice < 1.21f, "only the observer hears pain");
            }
            if (lethal) {
                if (!witness) require(fall(take(h.packet("player_combat_kill"))), "fall translation on the death screen");
                require(fall(take(h.packet("system_chat"))) && take(h.packet("entity_event")) == h.wire.entity_event(owner, 3),
                        "one public fall death before teleport sound");
            }
            require(take(h.packet("sound")) == h.wire.player_sound(Sound::pearl_teleport, ball.position, 1, 1, server::scatter(3)) &&
                    take(h.packet("remove_entities")) == h.wire.remove_entities({id}), "sound before retirement");
            if (!witness) require(take(h.packet("set_health")) == h.wire.set_health(lethal ? 0 : 15, 20, 5),
                                  "the private vital update follows retirement");
            require(i == frames.size(), "no second death or private response to a witness");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

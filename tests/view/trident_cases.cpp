// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"

namespace circuit::test {
namespace {
CIRCUIT_TEST("trident metadata and launch sounds distinguish loyalty, glint, ground and spin") {
    using Cue = server::Wire::TridentSound;
    using protocol::Writer;
    for (const int version : {769, 772}) {
        const server::Wire wire(version, {});
        const int meta = version == 769 ? 0x5d : 0x5c;
        const int sound = wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "sound");
        const int attached = wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "sound_entity");
        const int shift = version == 769 ? 0 : 41;
        for (const auto& [level, holder] : {std::pair{0, 1431}, {1, 1428}, {2, 1429}, {3, 1430}, {255, 1430}}) {
            const auto expected = Writer{}.varint(attached).varint(holder + shift).varint(7).varint(11)
                .f32(1).f32(1).i64(71).take();
            require(wire.trident_launch(11, static_cast<std::uint8_t>(level), 71) == expected, "entity sound");
        }
        for (const auto& [cue, holder] : {std::pair{Cue::hit, 1425}, {Cue::ground, 1426}, {Cue::loyalty, 1427},
                                         {Cue::drowned, 473}}) {
            const auto offset = cue == Cue::drowned ? (version == 769 ? 0 : 12) : shift;
            const auto expected = Writer{}.varint(sound).varint(holder + offset).varint(cue == Cue::drowned ? 5 : 6)
                .i32(4).i32(-467).i32(63).f32(cue == Cue::loyalty ? 10.f : 1.f).f32(1.125f).i64(78).take();
            require(wire.trident_sound(cue, 4, -467, 63, 1.125f, 78) == expected, "world sound");
        }
        const auto birth = Writer{}.varint(meta).varint(11).u8(11).varint(0).u8(127)
            .u8(12).varint(8).boolean(true).u8(255).take();
        require(wire.trident_metadata(11, {.loyalty = 127, .glint = true}) == birth, "enchanted trident");
        const auto landed = Writer{}.varint(meta).varint(11).u8(10).varint(8).boolean(true).u8(255).take();
        require(wire.trident_metadata(11, {.in_ground = true}) == landed, "ground contact");
        const auto turn = Writer{}.varint(meta).varint(11).u8(8).varint(0).u8(2)
            .u8(10).varint(8).boolean(false).u8(255).take();
        require(wire.trident_metadata(11, {.returning = true, .in_ground = false}) == turn, "return flags");
    }
}
} // namespace
} // namespace circuit::test

namespace circuit::test::avatar {
namespace {
std::shared_ptr<server::ServerData> trident_resources(const char* version) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return {};
    return std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
}

struct Spear : Host {
    const server::ServerData& data;
    int sequence{};
    Spear(const char* version, const std::shared_ptr<server::ServerData>& resources, std::uint8_t mode = 0,
          std::function<void(std::string_view)> fault = {})
        : Host(version, portal_rules, nullptr, mode, false, resources, false, 2, false, engine_under_test(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {}, std::move(fault)),
          data(*resources) {
        join();
        tick();
    }

    ItemStack weapon(std::string_view text) const {
        const auto ctx = server::component_context(bundle, data.registries);
        const auto result = server::item_argument(text, *protocol::ContentTables::for_protocol(bundle.protocol),
                                                  wire.components(), ctx);
        require(result && result->consumed == text.size(), text);
        return result->stack;
    }
    void equip(ItemStack stack, bool off = false) {
        tick({SetPlayerSlot{player, static_cast<std::uint8_t>(off ? 45 : 36), stack}});
        selected({});
    }
    void raise(bool off = false) {
        input(play("use_item").varint(off ? 1 : 0).varint(++sequence).f32(0).f32(0).take());
    }
    void release() { input(play("player_action").varint(5).position({}).i8(0).varint(0).take()); }
    Bytes flags(std::uint8_t living) const {
        server::Wire::PlayerData info{};
        info.living = living;
        return wire.player_data(sessions.find(id)->number, info);
    }
    void hold(int turns, bool off = false) {
        raise(off);
        for (int turn = 0; turn < turns; ++turn) tick();
        require(selected({packet("set_entity_data")}) == std::vector<Bytes>{flags(off ? 3 : 1)}, "one raise");
    }
    void rain() {
        tick({SetWeather{WeatherKind::rain, 1000}});
        for (int turn = 0; turn < 40; ++turn) tick();
        require(engine->globals().weather.rain_visible(), "rain reaches the player");
        selected({});
    }
    auto spin_turn(const runtime::Engine& closed) {
        sessions.process(network, out, closed);
        sessions.prepare_frozen();
        const auto inputs = queue.drain();
        require(inputs.size() == 1, "one frozen Riptide action");
        auto receipt = engine->apply_command_prefix(inputs);
        sessions.commit_prefix(inputs, receipt);
        publish_closed(closed);
        return receipt;
    }
    std::unique_ptr<runtime::Engine> freeze() {
        auto saved = engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data.game;
        sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, out);
        return engine_under_test()(bundle, 7, options, &saved);
    }
    void publish_closed(const runtime::Engine& closed) {
        sessions.publish(closed, out);
        out.flush();
        require(engine->time() == closed.time(), "frozen world clock");
    }
    void close_prefix(const runtime::Engine& closed) {
        sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, out);
        sessions.prepare_tick(closed);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }
    void check_throw(const gameplay::Entity& entity, bool off) {
        const int spawn_id = packet("add_entity"), meta = packet("set_entity_data"), sound = packet("sound_entity");
        const auto frames = selected({spawn_id, meta, sound, packet("cooldown")});
        require(frames.size() == 6 && protocol::open_packet(frames.front())->id == spawn_id, "one launch and cue");
        const auto number = protocol::open_packet(frames[0])->fields.varint().value();
        const auto& t = entity.trident();
        const auto expected = wire.spawn_entity(number, {entity.uuid.high, entity.uuid.low},
            bundle.protocol == 769 ? 128 : 130, entity.position, t.pitch, t.yaw, 0, sessions.find(id)->number,
            entity.velocity);
        const auto data_packet = wire.trident_metadata(number, {.loyalty = 3, .glint = true});
        auto cue = protocol::open_packet(frames.at(2)).value();
        require(frames[0] == expected && frames[1] == data_packet && cue.id == sound &&
                cue.fields.varint() == (bundle.protocol == 769 ? 1431 : 1472) &&
                cue.fields.varint() == 7 && cue.fields.varint() == number &&
                frames[3] == wire.cooldown("x:throw", 40) && frames[4] == data_packet &&
                frames[5] == flags(off ? 2 : 0), "owner, enchantments, attached cue, cooldown and lowered arm");
    }
};
constexpr auto loyal = R"(trident[enchantments={loyalty:3},use_cooldown={seconds:2f,cooldown_group:"x:throw"}])";

CIRCUIT_TEST("trident release requires ten player turns and one spare durability after throwing") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto data = trident_resources(version);
        if (!data) continue;
        Spear h(version, data);
        const auto held = h.weapon(loyal);
        h.equip(held, true);
        h.hold(9, true);
        h.release();
        h.tick();
        require(h.engine->player(player)->slots[45] == held &&
                h.selected({h.packet("add_entity"), h.packet("sound_entity"), h.packet("cooldown"),
                            h.packet("set_entity_data")}) == std::vector<Bytes>{h.flags(2)}, "early release");
        h.hold(10, true);
        h.release();
        h.release();
        h.tick();
        const auto& events = h.engine->events();
        const auto sound = std::ranges::find(events, TraceKind::trident_throw_sound, &TraceRecord::kind);
        require(sound != events.end() && h.engine->player(player)->slots[45].empty(), "one successful throw");
        const auto entity = h.engine->appearance(level, {sound->a}).value();
        require(entity.trident().owner == player && entity.trident().pickup == 1 &&
                entity.trident().projectile.damage == 1 && entity.position.y == 1.62f - static_cast<double>(.1f),
                "thrown weapon carries damage and starts below the eyes");
        h.check_throw(entity, true);
        for (std::uint8_t mode : {0, 1}) {
            Spear edge(version, data, mode);
            edge.equip({items::trident, 1, 249});
            edge.raise();
            edge.tick();
            require(edge.selected({edge.packet("set_entity_data")}).empty(), "last durability cannot be thrown");
            edge.equip({items::trident, 1, 248});
            edge.hold(10);
            edge.release();
            edge.tick();
            const auto& log = edge.engine->events();
            const auto cue = std::ranges::find(log, TraceKind::trident_throw_sound, &TraceRecord::kind);
            require(cue != log.end(), "two durability remaining");
            const auto shot = edge.engine->appearance(level, {cue->a}).value();
            require(shot.trident().pickup == (mode ? 2 : 1) && shot.trident().projectile.damage == (mode ? 248 : 249) &&
                    edge.engine->player(player)->slots[36].count == mode, "creative pickup and survival debit");
        }
    }
}

CIRCUIT_TEST("trident frozen launch validates attachment, commits once and closes without reissuing the throw") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto data = trident_resources(version);
        if (!data) continue;
        Spear h(version, data);
        h.equip(h.weapon(loyal));
        auto closed = h.freeze();
        h.raise();
        for (int turn = 0; turn < 10; ++turn) {
            h.sessions.process(h.network, h.out, *closed);
            h.sessions.prepare_frozen();
            require(h.queue.size() == 0, "draw alone has no command");
            h.publish_closed(*closed);
        }
        h.selected({});
        h.release();
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.prepare_frozen();
        const auto batch = h.queue.drain();
        require(batch.size() == 1 && contracts::get<PlayerTrident>(batch.front().body).ticks == 10, "actual draw clock");
        const auto receipt = h.engine->apply_command_prefix(batch);
        require(receipt.thrown_tridents.size() == 1 && receipt.active_spins.empty(), "isolated launch receipt");
        const auto invalid = [&](auto mutate) {
            auto changed = receipt;
            mutate(changed);
            try { h.sessions.commit_prefix(batch, changed); }
            catch (const std::logic_error&) { return; }
            require(false, "accepted invalid launch receipt");
        };
        invalid([](auto& r) { r.thrown_tridents.clear(); });
        invalid([](auto& r) { ++r.thrown_tridents.front().trident().owner.lo; });
        invalid([](auto& r) { ++r.events.at(4).a; });
        invalid([](auto& r) { r.active_spins[PlayerKey{88, 77}] = 20; });
        h.sessions.commit_prefix(batch, receipt);
        h.publish_closed(*closed);
        h.check_throw(receipt.thrown_tridents.front(), false);
        h.publish_closed(*closed);
        h.close_prefix(*closed);
        require(h.selected({h.packet("add_entity"), h.packet("sound_entity"), h.packet("cooldown")}).empty() &&
                h.engine->player(player)->slots[36].empty(), "thaw preserves launch without replay");
    }
}

CIRCUIT_TEST("trident Riptide tracks a grounded launch and enters the live spin pose once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto data = trident_resources(version);
        if (!data) continue;
        Spear h(version, data);
        h.equip(h.weapon("trident[enchantments={riptide:2}]"));
        h.move(.5);
        h.rain();
        h.hold(10);
        h.release();
        h.tick();
        const auto body = h.engine->player(player)->avatar.value();
        require(body.spin_ticks && body.position.y > 1 && h.sessions.find(h.id)->position == body.position,
                "the camera follows the accepted lift without another movement report");
        const auto changes = std::vector{h.packet("player_position"), h.packet("set_entity_data")};
        require(h.selected(changes) == std::vector<Bytes>{h.flags(4)}, "the owner predicts the rise and receives the spin bit");
        server::Wire::PlayerData pose{};
        pose.pose = 4;
        h.tick();
        require(h.selected(changes) == std::vector<Bytes>{h.wire.player_data(h.sessions.find(h.id)->number, pose)},
                "the body rotates on the next player turn");
        h.tick();
        require(h.selected(changes).empty(), "the pose stays active");
    }
}

CIRCUIT_TEST("trident Riptide uses a separate frozen player clock and stops after twenty turns") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto data = trident_resources(version);
        if (!data) continue;
        Spear h(version, data);
        h.equip(h.weapon("trident[enchantments={riptide:2}]"));
        h.raise();
        h.tick();
        require(h.selected({h.packet("set_entity_data")}).empty(), "dry trident stays down");
        h.rain();
        h.hold(10);
        const auto closed = h.freeze();
        h.release();
        const auto audio = h.packet("sound_entity"), meta = h.packet("set_entity_data");
        for (int turn = 0; turn <= 21; ++turn) {
            h.sessions.process(h.network, h.out, *closed);
            h.sessions.prepare_frozen();
            h.sessions.prepare_frozen();
            const auto batch = h.queue.drain();
            if (turn < 21) {
                require(batch.size() == 1 && (turn ? contracts::holds_alternative<PlayerSpinTick>(batch.front().body)
                                                   : contracts::holds_alternative<PlayerTrident>(batch.front().body)),
                        "one draw or spin command per player turn");
                auto receipt = h.engine->apply_command_prefix(batch);
                require(receipt.thrown_tridents.empty() &&
                        (turn == 20 ? receipt.active_spins.empty() : receipt.active_spins.at(player) == 20 - turn),
                        "only a live spin remains");
                if (!turn) {
                    auto broken = receipt;
                    broken.events.pop_back();
                    bool failed = false;
                    try { h.sessions.commit_prefix(batch, broken); }
                    catch (const std::logic_error&) { failed = true; }
                    require(failed, "truncated impulse rejected before publication");
                }
                h.sessions.commit_prefix(batch, receipt);
            } else require(batch.empty(), "finished spin is no longer scheduled");
            h.publish_closed(*closed);
            const auto frames = h.selected({audio, meta, h.packet("set_entity_motion"), h.packet("add_entity")});
            if (!turn) {
                require(frames.size() == 2 && protocol::open_packet(frames[0])->id == audio &&
                        protocol::open_packet(frames[0])->fields.varint() == (h.bundle.protocol == 769 ? 1429 : 1470) &&
                        frames[1] == h.flags(4), "user predicts the boost and only receives the cue and spin bit");
            } else if (turn == 1 || turn == 20) {
                server::Wire::PlayerData pose{};
                pose.pose = turn == 1 ? 4 : 0;
                if (turn == 20) pose.living = 0;
                require(frames == std::vector<Bytes>{h.wire.player_data(h.sessions.find(h.id)->number, pose)},
                        "pose enters on the next turn and ends with the spin flag");
            } else require(frames.empty(), "quiet spin turn");
        }
        h.close_prefix(*closed);
        const auto final = h.engine->player(player).value();
        require(final.slots[36].damage == 1 && !final.avatar->spin_ticks &&
                h.selected({audio, h.packet("add_entity")}).empty(), "thaw does not repeat the action");
    }
}

CIRCUIT_TEST("trident Riptide contact damages the animal and wears only the spinning hand") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = trident_resources(version);
        if (!data) continue;
        for (bool frozen : {false, true}) {
            Spear h(version, data);
            h.rain();
            h.tick({SetPlayerSlot{player, 36, {items::iron_sword, 1}},
                    SpawnAnimal{AnimalSpecies::cow, {.5, 0., 1.15}}});
            const auto adds = h.selected({h.packet("add_entity")});
            require(adds.size() == 1, "one contact target");
            const auto number = protocol::open_packet(adds[0])->fields.varint().value();
            auto spear = h.weapon("trident[enchantments={riptide:2}]");
            if (frozen) spear.damage = 248;
            h.equip(spear, true);
            h.hold(10, true);
            const auto closed = frozen ? h.freeze() : nullptr;
            h.release();
            if (closed) {
                const auto launch = h.spin_turn(*closed);
                require(launch.active_spins.at(player) == 20, "the attack starts after the launch");
                const auto impact = h.spin_turn(*closed);
                require(impact.active_spins.empty() && impact.spin_vitals.empty() && impact.spin_drops.empty(),
                        "cow ends the spin without a player victim or a drop");
            } else h.tick();
            const auto damage = h.packet("damage_event");
            const auto frames = h.selected({damage, h.packet("set_entity_data"), h.packet("entity_event")});
            server::Wire::PlayerData health{};
            health.health = 2.f;
            const auto changed = h.wire.player_data(number, health);
            const auto wound = std::ranges::find_if(frames, [&](const auto& f) {
                return protocol::open_packet(f)->id == damage;
            });
            require(wound != frames.end() && wound < std::ranges::find(frames, changed) &&
                    std::ranges::count(frames, changed) == 1, "a single eight-point animal strike");
            if (closed) {
                require(std::ranges::count(frames, h.wire.entity_event(h.sessions.find(h.id)->number, 48)) == 1,
                        "only the offhand breaks");
                h.close_prefix(*closed);
                require(h.selected({damage, h.packet("entity_event")}).empty(), "no replayed wound on thaw");
            }
            const auto inventory = h.engine->player(player).value();
            require(inventory.slots[36] == ItemStack{items::iron_sword, 1} &&
                    (frozen ? inventory.slots[45].empty() : inventory.slots[45].damage == 2) &&
                    !inventory.avatar->spin_ticks && h.engine->entity(level, {1})->animal_health() == 2.f,
                    "the sword is untouched and the trident paid the launch and contact costs");
        }
    }
}

CIRCUIT_TEST("trident frozen Riptide publishes only the struck player's armor and vitals") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = trident_resources(version);
        if (!data) continue;
        Spear h(version, data);
        constexpr PlayerKey target{2, 9};
        const auto observer = h.network.connect(h.bundle.protocol);
        const auto peer = observer->id();
        h.network.admit({observer, {protocol::Uuid{target.hi, target.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.tick({SetPlayerSlot{target, 6, {items::iron_chestplate, 1}}});
        h.rain();
        h.equip(h.weapon("trident[enchantments={riptide:2}]"));
        h.hold(10);
        auto closed = h.freeze();
        std::size_t read{};
        h.selected(peer, read, {});
        h.release();
        h.spin_turn(*closed);
        h.sessions.prepare_frozen();
        const auto group = h.queue.drain();
        require(group.size() == 1 && contracts::holds_alternative<PlayerSpinTick>(group[0].body), "one spin tick");
        const auto impact = h.engine->apply_command_prefix(group);
        require(impact.spin_vitals.size() == 1 && impact.spin_vitals.contains(target) &&
                std::ranges::any_of(impact.slots, [&](const auto& s) {
                    return s.player == target && s.slot == 6 && s.value.damage == 2;
                }), "attacked armor belongs to Bob");
        auto foreign = impact;
        foreign.spin_vitals[player] = foreign.spin_vitals.at(target);
        bool rejected = false;
        try { h.sessions.commit_prefix(group, foreign); }
        catch (const std::logic_error&) { rejected = true; }
        require(rejected, "the attacker has no reflected damage");
        h.sessions.commit_prefix(group, impact);
        h.publish_closed(*closed);
        const auto kind = h.packet("damage_event"), hp = h.packet("set_health");
        const auto frames = h.selected(peer, read, {kind, hp});
        const auto& after = impact.spin_vitals.at(target);
        require(after.health > 12 && after.health < 20 && frames.size() == 2 &&
                protocol::open_packet(frames.front())->id == kind &&
                frames.back() == h.wire.set_health(after.health, after.food, after.saturation),
                "Riptide through armor is visible without advancing the world");
        h.close_prefix(*closed);
        require(h.selected(peer, read, {kind}).empty() && h.engine->player(target)->slots[6].damage == 2,
                "the hit is presented once and armor remains worn");
    }
}

CIRCUIT_TEST("trident blocks placed in a frozen group are shown after the Riptide contact of the group failed") {
    constexpr PlayerKey builder{2, 9};
    constexpr BlockPos base{-2, 0, 2}, at{-2, 1, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = trident_resources(version);
        if (!data) continue;
        std::vector<std::string> reports;
        Spear h(version, data, 0, [&](std::string_view text) { reports.emplace_back(text); });
        const auto observer = h.network.connect(h.bundle.protocol);
        const auto peer = observer->id();
        h.network.admit({observer, {protocol::Uuid{builder.hi, builder.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.rain();
        h.network.receive(peer, h.play("move_player_pos").f64(-2.5).f64(0).f64(.5).u8(1).take());
        h.tick({place(base, blocks::stone()), SetPlayerSlot{builder, 36, {items::oak_sign, 1}},
                SpawnAnimal{AnimalSpecies::cow, {.5, 0., 1.15}}});
        h.equip(h.weapon("trident[enchantments={riptide:2}]"), true);
        h.hold(10, true);
        auto closed = h.freeze();
        h.release();
        h.spin_turn(*closed);
        std::size_t read{};
        h.selected(peer, read, {});
        h.selected({});
        h.network.receive(peer, h.play("use_item_on").varint(0).position({base.x, base.y, base.z}).varint(1)
                                    .f32(.5f).f32(1.f).f32(.5f).boolean(false).boolean(false).varint(1).take());
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.prepare_frozen();
        const auto group = h.queue.drain();
        require(group.size() == 2, "a sign and one spin tick");
        auto receipt = h.engine->apply_command_prefix(group);
        const auto wound = std::ranges::find(receipt.events, TraceKind::animal_strike, &TraceRecord::kind);
        require(wound != receipt.events.end() && std::ranges::any_of(receipt.events, [&](const auto& e) {
                    return e.kind == TraceKind::block_changed && e.pos == at;
                }), "the cow is hit and the sign stands");
        // More health than any cow has.
        wound->b = std::uint64_t{std::bit_cast<std::uint32_t>(100.f)} << 32 | std::bit_cast<std::uint32_t>(99.f);
        h.sessions.commit_prefix(group, receipt);
        h.publish_closed(*closed);
        require(reports.size() == 1 && reports.front().contains("invalid frozen animal health"),
                std::format("the group fails after its check: {}", reports.size()));
        h.close_prefix(*closed);
        for (int i = 0; i < 25; ++i) h.tick();
        const auto sent = h.selected({h.packet("block_update"), h.packet("section_blocks_update"), h.packet("level_chunk_with_light")});
        require(!sent.empty(), "the sign reaches the client");
    }
}

CIRCUIT_TEST("trident Loyalty shows the wall hit, return and recovery to the owner and a witness") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = trident_resources(version);
        if (!data) continue;
        Spear h(version, data);
        constexpr PlayerKey other{2, 9};
        const auto witness = h.network.connect(h.bundle.protocol);
        const auto peer = witness->id();
        h.network.admit({witness, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.network.receive(peer, h.play("move_player_pos_rot").f64(3.5).f64(0).f64(.5).f32(0).f32(0).u8(1).take());
        h.tick({place({0, 1, 8}, blocks::stone())});
        auto spear = h.weapon(loyal);
        h.equip(spear);
        h.hold(10);
        std::size_t cursor{};
        h.selected(peer, cursor, {});
        h.release();
        h.tick();
        const auto spawn = h.packet("add_entity"), meta = h.packet("set_entity_data");
        const auto sound = h.packet("sound"), grant = h.packet("container_set_slot");
        const auto pickup = h.packet("take_item_entity"), retire = h.packet("remove_entities");
        const std::vector<int> kinds{spawn, meta, sound, pickup, grant, retire};
        const auto events = h.engine->events();
        const auto thrown = std::ranges::find(events, TraceKind::trident_throw_sound, &TraceRecord::kind);
        require(thrown != events.end(), "the owner releases one trident");
        const EntityId projectile{thrown->a};
        bool stuck{}, heading_home{};
        for (int tick = 0; tick < 48; ++tick) {
            const auto entity = h.engine->entity(level, projectile);
            if (!entity) break;
            stuck |= entity->trident().in_ground;
            heading_home |= entity->trident().returning;
            h.tick();
        }
        ++spear.damage;
        require(stuck && heading_home && !h.engine->entity(level, projectile) &&
                h.engine->player(player)->slots[36] == spear && h.engine->player(other)->slots[36].empty(),
                "only the owner recovers the original enchanted weapon with one point of wear");
        auto check = [&](const std::vector<Bytes>& frames, bool owner) {
            const int shift = h.bundle.protocol == 769 ? 0 : 41;
            int number{};
            std::vector<std::string_view> seen;
            for (const auto& frame : frames) {
                auto packet = protocol::open_packet(frame).value();
                if (packet.id == spawn) {
                    require(!number, "return does not spawn a second entity");
                    number = packet.fields.varint().value();
                } else if (packet.id == sound) {
                    const auto id = packet.fields.varint().value();
                    if (id == 1426 + shift) seen.push_back("impact");
                    if (id == 1427 + shift) seen.push_back("loyalty");
                } else if (packet.id == meta && number) {
                    if (frame == h.wire.trident_metadata(number, {.in_ground = true})) seen.push_back("stuck");
                    if (frame == h.wire.trident_metadata(number, {.returning = true})) seen.push_back("return");
                } else if (packet.id == pickup) {
                    require(packet.fields.varint() == number && packet.fields.varint().value() > 0 &&
                            packet.fields.varint() == 1, "collect exactly the same trident");
                    seen.push_back("collect");
                } else if (packet.id == grant && !seen.empty()) {
                    seen.push_back("slot");
                } else if (packet.id == retire && frame == h.wire.remove_entities({number})) {
                    seen.push_back("retire");
                }
            }
            std::vector<std::string_view> expected{"impact", "stuck", "loyalty", "return", "collect"};
            if (owner) expected.push_back("slot");
            expected.push_back("retire");
            require(number && seen == expected, "collect before retirement with a slot update only for the owner");
        };
        check(h.selected(kinds), true);
        check(h.selected(peer, cursor, kinds), false);
    }
}
} // namespace
} // namespace circuit::test::avatar

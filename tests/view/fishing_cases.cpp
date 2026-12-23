// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/contracts/fishing.hpp>
#include <circuit/gameplay/game_data.hpp>

namespace circuit::test::avatar {
namespace {

struct Angler : Host {
    const server::ServerData& data;
    int sequence{};
    Angler(const char* version, const std::shared_ptr<server::ServerData>& resources)
        : Host(version, portal_rules, nullptr, 0, false, resources, false, 2, false, engine_under_test()),
          data(*resources) {
        join();
        tick();
        tick({SetPlayerSlot{player, 36, {items::fishing_rod, 1}}, SetPlayerSlot{player, 45, {items::fishing_rod, 1}}});
        selected({});
    }
    void use(bool off = false) {
        input(play("use_item").varint(off ? 1 : 0).varint(++sequence).f32(0).f32(0).take());
    }
    auto open(const WorldDump& saved) {
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        options.data = data.game;
        return engine_under_test()(bundle, 7, options, &saved);
    }
    auto freeze() {
        sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, out);
        return open(engine->dump());
    }
    auto receive(const runtime::Engine& closed, bool off = false) {
        use(off);
        sessions.process(network, out, closed);
        sessions.prepare_frozen();
        const auto batch = queue.drain();
        require(batch.size() == 1, "one use per fishing action");
        const auto& action = contracts::get<PlayerFishing>(batch.front().body);
        require(action.player == player && action.slot == (off ? 45 : 36) && !action.pitch && !action.yaw,
                "the actual hand and cast heading reach simulation");
        return batch;
    }
    void publish(const runtime::Engine& closed) {
        sessions.publish(closed, out);
        out.flush();
        require(engine->time() == closed.time(), "no world tick during a cast");
    }
    void thaw(const runtime::Engine& closed) {
        sessions.ticking({20, false, 0}, view::Sessions::TickNotice::none, out);
        sessions.prepare_tick(closed);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }
    auto events() { return selected({packet("add_entity"), packet("sound"), packet("remove_entities")}); }
    int launch(const std::vector<Bytes>& frames, const Entity& body) const {
        const auto sound = protocol::open_packet(frames.at(0));
        const auto spawn = protocol::open_packet(frames.at(1));
        require(sound->id == packet("sound") && spawn->id == packet("add_entity"), "cast cue before spawn");
        auto reader = sound->fields;
        require(reader.varint().value() == (bundle.protocol == 769 ? 545 : 558) && reader.varint().value() == 6 &&
                reader.i32().value() == 4 && reader.i32().value() == 0 && reader.i32().value() == 4 &&
                reader.f32().value() == .5f, "neutral cue at feet");
        auto fields = spawn->fields;
        const auto number = fields.varint().value();
        require(frames[1] == wire.spawn_entity(number, {body.uuid.high, body.uuid.low},
                bundle.protocol == 769 ? 148 : 150, body.position, body.fishing().pitch, body.fishing().yaw,
                0, sessions.find(id)->number, body.velocity), "bobber uses the caster network identity");
        return number;
    }
    void retired(const Bytes& gone, const Bytes& cue, int number) const {
        auto frame = protocol::open_packet(cue).value();
        require(gone == wire.remove_entities({number}) && frame.id == packet("sound") &&
                frame.fields.varint().value() == (bundle.protocol == 769 ? 543 : 556),
                "remove the tracked bobber before the reel cue");
    }
};

std::shared_ptr<server::ServerData> fishing_data(const char* version) {
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return {};
    return std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
}

CIRCUIT_TEST("fishing cast and reel in one input batch preserve order and the original caster network ID") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = fishing_data(version);
        if (!data) continue;
        Angler h(version, data);
        h.use();
        h.use(true);
        h.tick();
        const auto events = h.events();
        const auto cast = of_kind(h.engine->events(), TraceKind::fishing_cast);
        require(events.size() == 4 && cast.size() == 1, "two cues, one appearance and one retirement");
        const auto number = h.launch(events, *h.engine->appearance(level, {cast.front().a}));
        h.retired(events[2], events[3], number);
        require(h.engine->dump().level(level).entities.empty() && !h.engine->player(player)->slots[45].damage,
                "a dry reel leaves the second hand unchanged");
    }
}

CIRCUIT_TEST("fishing frozen cast rejects incomplete appearances and never replays on thaw") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = fishing_data(version);
        if (!data) continue;
        Angler h(version, data);
        auto closed = h.freeze();
        const auto cast = h.receive(*closed);
        const auto receipt = h.engine->apply_command_prefix(cast);
        require(receipt.fishing_entities.size() == 1 && receipt.events.size() == 5, "one complete launch");
        const auto reject = [&](auto mutate) {
            auto changed = receipt;
            mutate(changed);
            try { h.sessions.commit_prefix(cast, changed); }
            catch (const std::logic_error&) { return; }
            require(false, "accepted a malformed fishing receipt");
        };
        reject([](auto& bad) { bad.fishing_entities.clear(); });
        reject([](auto& bad) { ++bad.fishing_entities.front().fishing().owner.lo; });
        reject([](auto& bad) { ++bad.events.back().a; });
        reject([](auto& bad) { bad.events.pop_back(); });
        h.sessions.commit_prefix(cast, receipt);
        h.publish(*closed);
        const auto created = h.events();
        require(created.size() == 2, "one frozen cast");
        const auto line = h.launch(created, receipt.fishing_entities.front());
        h.publish(*closed);
        require(h.events().empty(), "the same prefix publishes once");
        const auto reel = h.receive(*closed, true);
        const auto done = h.engine->apply_command_prefix(reel);
        h.sessions.commit_prefix(reel, done);
        h.publish(*closed);
        const auto end = h.events();
        require(end.size() == 2, "one frozen reel");
        h.retired(end.front(), end.back(), line);
        h.thaw(*closed);
        require(h.events().empty() && h.engine->dump().level(level).entities.empty(), "no ghost line on thaw");
    }
}

CIRCUIT_TEST("fishing bite projects one splash burst and one item and orb on a frozen reel") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = fishing_data(version);
        if (!data) continue;
        Angler h(version, data);
        h.use();
        h.tick({place({0, 0, 5}, blocks::water_source())});
        const auto flight = h.events();
        const auto cast = of_kind(h.engine->events(), TraceKind::fishing_cast);
        const auto number = h.launch(flight, *h.engine->appearance(level, {cast.at(0).a}));
        // Resume one turn before the bite instead of guessing the wait from a wall clock.
        auto saved = h.engine->dump();
        auto& body = saved.level(level).entities.at(0);
        require(body.kind == EntityKind::fishing_bobber, "active hook");
        body.position = {.5, .25, 5.5};
        body.velocity = {};
        body.fishing().state = FishingState::bobbing;
        body.fishing().approach = 1;
        body.fishing().submerged = true;
        h.engine = h.open(saved);
        h.tick();
        const auto bite = h.selected({h.packet("sound"), h.packet("level_particles"), h.packet("set_entity_data"),
                                      h.packet("set_entity_motion"), h.packet("move_entity_pos"),
                                      h.packet("move_entity_pos_rot"), h.packet("entity_position_sync")});
        auto cue = std::ranges::find_if(bite, [&](const auto& frame) {
            return protocol::open_packet(frame)->id == h.packet("sound");
        });
        require(bite.end() - cue == 6 && cue[1] == h.wire.particles(server::Wire::Particle::bubble, {.5, .75, 5.5}, {.25, 0, .25}, .2f, 6) &&
                cue[2] == h.wire.particles(server::Wire::Particle::fishing, {.5, .75, 5.5}, {.25, 0, .25}, .2f, 6) &&
                protocol::open_packet(cue[3])->id == h.packet("set_entity_motion") &&
                cue[5] == h.wire.fishing_metadata(number, std::nullopt, true),
                "a bite sends two particle packets, velocity and movement before the biting bit");
        auto closed = h.freeze();
        const auto use = h.receive(*closed);
        const auto receipt = h.engine->apply_command_prefix(use);
        require(receipt.fishing_entities.size() == 2 && receipt.fishing_entities.front().kind == EntityKind::item &&
                receipt.fishing_entities.back().kind == EntityKind::experience_orb, "captured both real appearances");
        for (bool forged : {false, true}) {
            auto bad = receipt;
            if (forged) bad.fishing_entities[1].velocity.x += 1;
            else bad.fishing_entities.pop_back();
            bool refused{};
            try { h.sessions.commit_prefix(use, bad); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "reject missing or forged reward without applying the prefix");
        }
        h.sessions.commit_prefix(use, receipt);
        h.publish(*closed);
        const auto orb = h.packet(h.bundle.protocol == 772 ? "add_entity" : "add_experience_orb");
        const auto packet_types = std::vector{h.packet("add_entity"), orb, h.packet("remove_entities"), h.packet("sound")};
        const auto rewards = h.selected(packet_types);
        require(rewards.size() == 4 && protocol::open_packet(rewards[0])->id == h.packet("add_entity") &&
                protocol::open_packet(rewards[1])->id == orb, "show both rewards before retiring the hook");
        h.retired(rewards[2], rewards[3], number);
        h.publish(*closed);
        require(h.selected(packet_types).empty(), "no repeat while paused");
        h.thaw(*closed);
        require(h.selected({h.packet("add_entity"), orb}).empty() && h.engine->player(player)->slots[36].damage == 1,
                "no duplicated reward or wear");
    }
}

CIRCUIT_TEST("fishing retract status precedes a single non-player impulse and rejects a borrowed identity") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = fishing_data(version);
        if (!data) continue;
        Angler h(version, data);
        h.tick({SpawnAnimal{AnimalSpecies::cow, {.5, .25, 4.5}}});
        const auto birth = h.events();
        const auto cow = protocol::open_packet(birth.at(0))->fields.varint().value();
        h.use();
        h.tick();
        const auto flight = h.events();
        const auto cast = of_kind(h.engine->events(), TraceKind::fishing_cast);
        const auto line = h.launch(flight, *h.engine->appearance(level, {cast.at(0).a}));
        bool attached{};
        for (unsigned turn = 0; turn < 6; ++turn) {
            h.tick();
            for (const auto& update : h.selected({h.packet("set_entity_data")}))
                attached |= update == h.wire.fishing_metadata(line, cow + 1, std::nullopt);
        }
        require(attached, "metadata 8 points to the per-observer target number plus one");
        auto closed = h.freeze();
        const auto use = h.receive(*closed);
        const auto receipt = h.engine->apply_command_prefix(use);
        const auto impulse = of_kind(receipt.events, TraceKind::fishing_impulse);
        require(impulse.size() == 1, "the creature has its own push");
        for (int trial : {0, 1, 2}) {
            auto bad = receipt;
            auto target = std::ranges::find(bad.events, TraceKind::fishing_pull_entity, &TraceRecord::kind);
            require(target != bad.events.end(), "tracked pull identity");
            if (!trial) target->b = target->a;
            else if (trial == 1) target[1].b = double_bits(std::numeric_limits<double>::infinity());
            else bad.events.erase(target + 1);
            bool refused{};
            try { h.sessions.commit_prefix(use, bad); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "refuse truncated or misdirected pull");
        }
        h.sessions.commit_prefix(use, receipt);
        h.publish(*closed);
        const auto frames = h.selected({h.packet("entity_event"), h.packet("remove_entities"), h.packet("sound"),
                                        h.packet("set_entity_motion")});
        const auto& movement = impulse.front();
        require(frames.size() == 4 && frames[0] == h.wire.entity_event(line, 31) &&
                frames[3] == h.wire.entity_motion(cow, {bits_double(movement.a), bits_double(movement.b), bits_double(movement.c)}),
                "status 31, retirement, reel and pulled creature velocity");
        h.retired(frames[1], frames[2], line);
        h.thaw(*closed);
        require(h.selected({h.packet("entity_event"), h.packet("remove_entities"), h.packet("sound")}).empty() &&
                h.engine->player(player)->slots[36].damage == 5, "one pull and one wear change");
    }
}

} // namespace
} // namespace circuit::test::avatar

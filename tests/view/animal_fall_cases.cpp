// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
WorldDump ledge(const char* version, EntityKind species, double height, bool loot) {
    Host start(version, portal_rules);
    start.tick({ticket(7, {}, 1), SetGameRule{"doMobLoot", loot}});
    auto state = start.engine->dump();
    auto& e = state.level(level).entities.emplace_back(species);
    e.assign_spawn_id({1});
    e.uuid = {93, 44};
    e.position = {4.5, height, 5.5};
    e.animal().activity.origin = animal::BreedOrigin::born;
    if (species == EntityKind::chicken) e.animal().timers.egg_lay_time = 6800;
    state.next_entity_id = 2;
    return state;
}

struct Fall : Host {
    int animal{};
    std::vector<int> events{packet("damage_event"), packet("entity_event"), packet("remove_entities"),
                            packet("add_entity"), packet("set_entity_motion"), packet("set_entity_data"),
                            packet("entity_position_sync")};

    Fall(const char* version, const WorldDump& state, runtime::EngineFactory factory,
         view::ChunkProjection camera = view::ChunkProjection::current)
        : Host(version, portal_rules, &state, 0, true, {}, false, 2, false, factory,
               std::numeric_limits<std::size_t>::max(), camera) {
        join();
        tick();
        tick();
        const auto adds = selected({packet("add_entity")});
        require(adds.size() == 1, "one tracked animal");
        animal = protocol::open_packet(adds[0])->fields.varint().value();
    }

    void tick() {
        // A slow reference lighting pass must not expire the witness
        // between two consecutive world ticks.
        const auto now = view::Sessions::Clock::time_point{} + std::chrono::milliseconds(50 * engine->time());
        sessions.process(network, out, *engine, {}, now);
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
        require(!network.delivered(id).kicked, "the witness remains connected during the fall");
    }

    std::vector<Bytes> frames() {
        auto bodies = selected(events);
        std::erase_if(bodies, [&](const auto& bytes) {
            auto p = protocol::open_packet(bytes).value();
            if (p.id == packet("add_entity")) return false;
            if (p.id == packet("remove_entities")) (void)p.fields.varint().value();
            return (p.id == packet("entity_event") ? p.fields.i32() : p.fields.varint()).value() != animal;
        });
        return bodies;
    }

    std::vector<Bytes> health(float hp) {
        const Vec3 speed{0, -.08 * .98F, 0};
        const auto motion = wire.entity_motion(animal, speed);
        const auto absolute = protocol::Writer().varint(packet("entity_position_sync")).varint(animal)
            .f64(4.5).f64(0).f64(5.5).f64(0).f64(speed.y).f64(0).f32(0).f32(0).boolean(true).take();
        protocol::Writer data;
        data.varint(packet("set_entity_data")).varint(animal);
        if (!hp) data.u8(6).varint(21).varint(7);
        return {motion, absolute, data.u8(9).varint(3).f32(hp).u8(255).take(), motion};
    }
};

CIRCUIT_TEST("a light impact reports its source immediately and the landing with the next tracker update") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool last : {false, true}) {
        const auto state = ledge(version, EntityKind::cow, 4, false);
        Fall h(version, state, last ? oracle::oracle_engine_factory() : runtime::strict_engine_factory());
        for (int t = 3; t <= 10; ++t) h.tick();
        (void)h.frames();
        h.sessions.ticking({40, true, last ? 1u : 2u}, view::Sessions::TickNotice::none, h.out);
        h.tick();
        auto sequence = h.health(9);
        const auto source = protocol::Writer().varint(h.bundle.protocol == 769 ? 26 : 25).varint(h.animal)
            .varint(10).varint(0).varint(0).boolean(false).take();
        std::vector<Bytes> expected{source};
        if (last) expected.insert(expected.end(), sequence.begin(), sequence.end());
        require(h.frames() == expected, "damage first and a paused final step also exposes the landing");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.frames().empty(), "republication does not release or duplicate an update");
        h.tick();
        if (last) sequence.clear();
        require(h.frames() == sequence, "an ongoing step releases the stored motion and health once");
    }
}

CIRCUIT_TEST("fatal landings bracket only their own drops and end with status sixty before removal") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool loot : {false, true}) {
        const auto state = ledge(version, EntityKind::sheep, 13.5, loot);
        Fall h(version, state, loot ? runtime::strict_engine_factory() : oracle::oracle_engine_factory());
        for (int t = 3; t <= 20; ++t) h.tick();
        (void)h.frames();
        h.tick();
        const auto hit = h.frames();
        const auto drops = h.engine->dump().level(level).entities.size() - 1;
        require((drops != 0) == loot && hit.size() == drops + 2 &&
                hit.front() == h.wire.damage_event(h.animal, 10) && hit.back() == h.wire.entity_event(h.animal, 3),
                "the actual death root closes after all item appearances, including zero drops");
        for (std::size_t i = 0; i < drops; ++i)
            require(protocol::open_packet(hit[i + 1])->id == h.packet("add_entity"), "loot appears before death status");
        h.tick();
        require(h.frames() == h.health(0), "the dying pose and zero health travel together");
        for (int t = 23; t <= 40; ++t) {
            h.tick();
            require(h.frames().empty(), "no repeated injury during the death countdown");
        }
        h.tick();
        require(h.frames() == std::vector<Bytes>{h.wire.entity_event(h.animal, 60), h.wire.remove_entities({h.animal})},
                "the status is delivered on the still-live network number");
    }
}

CIRCUIT_TEST("the old camera does not gain landing damage and a coasting chicken has no injury") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool legacy : {false, true}) {
        const auto state = ledge(version, legacy ? EntityKind::cow : EntityKind::chicken, 4, false);
        Fall h(version, state, runtime::strict_engine_factory(),
               legacy ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
        for (int t = 3; t <= 44; ++t) h.tick();
        require(h.selected({h.packet("entity_event"), h.packet("damage_event")}).empty(), "no hit packets");
        require(h.engine->entity(level, {1})->animal().injury.damage == (legacy ? 1 : 0), "camera does not change physics");
    }
}
CIRCUIT_TEST("landing dust uses the original support, pre-contact distance and an independent radius") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host seed(version, portal_rules);
        seed.tick({ticket(7, {}, 3), SetGameRule{"doMobLoot", false}});
        auto state = seed.engine->dump();
        const auto add = [&](EntityKind kind, double x, double distance) {
            const auto id = state.next_entity_id++;
            auto& e = state.level(level).entities.emplace_back(kind);
            e.assign_spawn_id({id});
            e.uuid = {93, id};
            e.position = {x, .125, .5};
            e.velocity.y = -.25;
            e.fall_distance = distance;
            e.animal().activity.origin = animal::BreedOrigin::born;
            if (kind == EntityKind::chicken) e.animal().timers.egg_lay_time = 6800;
        };
        add(EntityKind::cow, 4.5, 3.875);
        add(EntityKind::chicken, 7.5, 4.375);
        add(EntityKind::pig, -31.498, 39.875);
        add(EntityKind::sheep, 32.494, 39.875);
        add(EntityKind::cow, 9.5, 2.875);
        const bool older = seed.bundle.protocol == 769;
        for (bool legacy : {false, true}) {
            Host h(version, portal_rules, &state, 0, true, {}, false, 2, false,
                   older != legacy ? runtime::strict_engine_factory() : oracle::oracle_engine_factory(),
                   std::numeric_limits<std::size_t>::max(),
                   legacy ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
            h.join();
            h.tick();
            unsigned dust{}, injuries{};
            std::vector<Bytes> frames;
            for (const auto& e : h.engine->events()) {
                if (e.kind == TraceKind::animal_fall_hurt) {
                    ++injuries;
                    require(e.a != 2 && e.a != 5, "the chicken and low fall are harmless");
                    if (e.a == 1 && older) require(dust != 0, "particles precede the injury");
                }
                if (e.kind != TraceKind::animal_landing_particles) continue;
                ++dust;
                const auto x = bits_double(e.a);
                const Vec3 at{x, 0., .5};
                require(e.pos == block_of(at) && bits_double(e.b) == .5 &&
                        e.c >> 32 == gameplay::blocks::stone().raw(), "landing contact and original support");
                const auto count = x == 4.5 ? 40 : x == 7.5 ? (older ? 50 : 40) : 375;
                require(static_cast<std::uint32_t>(e.c) == static_cast<unsigned>(count),
                        "only the descent before contact emits dust, even for a high fall");
                if (!legacy && x != -31.498) frames.push_back(h.wire.landing_particles(at, 1, count));
            }
            require(dust == (older ? 4U : 3U) && injuries == 3, "damage and particle thresholds differ");
            require(h.selected({h.packet("level_particles")}) == frames,
                    "distance uses the receiver's block center even at a fractional boundary");
            h.tick();
            require(h.selected({h.packet("level_particles")}).empty(), "a stationary animal cannot land again");
        }
    }
}


CIRCUIT_TEST("animal effect profile marks a fully resisted landing with the exact amplifier") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const int amp : {4, 255}) {
        auto state = ledge(version, EntityKind::cow, 4, false);
        require(state.level(level).entities.front().set_splash_effects({{10, {{amp, 60}}}}),
                "apply complete resistance before a four block fall");
        Fall h(version, state, amp == 4 ? runtime::strict_engine_factory() : oracle::oracle_engine_factory());
        for (int t = 3; t <= 10; ++t) h.tick();
        (void)h.frames();
        h.tick();
        const auto& events = h.engine->events();
        const auto hit = std::ranges::find(events, TraceKind::animal_fall_hurt, &TraceRecord::kind);
        require(hit != events.end() && hit->c == 10 &&
                hit->b == encode_resisted_fall(10, static_cast<std::uint8_t>(amp)) &&
                h.engine->dump().level(level).entities.front().animal_health() == 10,
                "an accepted landing records the active amplifier and cannot lower health");
        const auto frames = h.frames();
        require(std::ranges::count(frames, h.wire.damage_event(h.animal, 10)) == 1,
                "the fall still has a single visible source");
    }
}
} // namespace
} // namespace circuit::test::avatar

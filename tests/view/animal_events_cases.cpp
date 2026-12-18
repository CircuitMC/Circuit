// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include <algorithm>
#include <map>
#include <stdexcept>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr auto love = TraceKind::animal_love_started;

struct Herd : Host {
    net::ConnId bob{};
    std::size_t cursor{};
    std::vector<int> animals;
    std::vector<int> kinds{packet("entity_event"), packet("container_set_slot"),
                           packet("container_set_content"), packet("block_changed_ack")};

    Herd(const char* version, bool creative = false,
         const runtime::EngineFactory& factory = runtime::server_engine_factory(),
         view::ChunkProjection projection = view::ChunkProjection::current)
        : Host(version, player_rules, nullptr, creative ? 1 : 0, true, {}, false, 2, false, factory,
               std::numeric_limits<std::size_t>::max(), projection) {
        join();
        connect();
        tick();
        owner();
        observer();
    }

    void connect() {
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        cursor = 0;
    }
    void spawn(int count = 1, AnimalSpecies species = AnimalSpecies::cow, int age = 0) {
        const auto food = species == AnimalSpecies::chicken ? items::wheat_seeds : items::wheat;
        std::vector<CommandBody> setup{SetPlayerSlot{player, 36, {food, 4}}};
        for (int i = 0; i < count; ++i)
            setup.push_back(SpawnAnimal{species, {0.5 + i, 0, 2.5}, age, 0,
                                        species == AnimalSpecies::chicken ? std::optional{6800} : std::nullopt});
        tick(std::move(setup));
        const auto adds = selected({packet("add_entity")});
        require(adds.size() == static_cast<std::size_t>(count) &&
                adds == selected(bob, cursor, {packet("add_entity")}), "both listeners have the same targets");
        for (const auto& add : adds) animals.push_back(protocol::open_packet(add)->fields.varint().value());
    }
    void use(std::size_t i) {
        input(play("interact").varint(animals.at(i)).varint(0).varint(0).boolean(false).take());
    }
    Bytes status(std::size_t i) const { return wire.entity_event(animals.at(i), 18); }
    std::vector<Bytes> owner() { return selected(kinds); }
    std::vector<Bytes> observer() { return selected(bob, cursor, kinds); }
};

CIRCUIT_TEST("adult feeding sends one status to each current viewer before a possible debit") {
    for (auto version : releases) for (auto species : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::chicken})
        for (bool creative : {false, true}) {
            Herd h(version, creative);
            h.spawn(1, species);
            h.use(0);
            h.tick();
            const auto food = species == AnimalSpecies::chicken ? items::wheat_seeds : items::wheat;
            std::vector<Bytes> expected{h.status(0)};
            if (!creative) expected.push_back(h.wire.container_slot(0, 3, 36, {h.item(food), 3}));
            require(h.owner() == expected && h.observer() == std::vector<Bytes>{h.status(0)} &&
                    std::ranges::count(h.engine->events(), love, &TraceRecord::kind) == 1,
                    "the status precedes survival consumption and also reaches a creative player");
            h.use(0);
            h.tick();
            require(h.owner().empty() && h.observer().empty(), "repeat while already in love produces no feedback");
        }
}

CIRCUIT_TEST("the separate feed command can start love but a bucket or juvenile use cannot") {
    for (auto version : releases) {
        Herd h(version);
        h.spawn();
        h.tick({PlayerUseAnimal{player, {1}, 0, false}});
        require(h.owner().empty() && h.observer().empty(), "a historical bucket command never feeds from wheat");
        h.tick({PlayerFeedAnimal{player, {1}, 0}});
        require(h.owner() == std::vector<Bytes>{h.status(0), h.wire.container_slot(0, 3, 36, {h.item(items::wheat), 3})}
                && h.observer() == std::vector<Bytes>{h.status(0)}, "the explicit feeding command has its own event");
        for (int age : {-401, 50}) {
            Herd other(version);
            other.spawn(1, AnimalSpecies::cow, age);
            other.use(0);
            other.tick();
            std::vector<Bytes> expected;
            if (age < 0) expected.push_back(other.wire.container_slot(0, 3, 36, {h.item(items::wheat), 3}));
            require(other.owner() == expected && other.observer().empty(),
                    "neither successful juvenile feeding nor an adult on cooldown starts love");
        }
        Herd old(version, false, runtime::server_engine_factory(), view::ChunkProjection::first_generation);
        old.spawn();
        old.tick({PlayerFeedAnimal{player, {1}, 0}});
        require(old.owner() == std::vector<Bytes>{old.wire.container_slot(0, 3, 36, {old.item(items::wheat), 3})} &&
                old.observer().empty(), "the recording projection has no new transient events");
    }
}

struct Held {
    Herd& h;
    std::unique_ptr<runtime::Engine> closed;
    Held(Herd& host, const runtime::EngineFactory& factory) : h(host) {
        const auto state = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        closed = factory(h.bundle, 7, options, &state);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::state, h.out);
    }
    auto take() {
        h.sessions.process(h.network, h.out, *closed);
        return h.queue.drain();
    }
    void publish() {
        h.sessions.publish(*closed, h.out, [](const auto&) { require(false, "no early trace observer"); });
        h.out.flush();
    }
    void apply() {
        const auto commands = take();
        h.sessions.commit_prefix(commands, h.engine->apply_command_prefix(commands));
        publish();
    }
    void finish() {
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::state, h.out);
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        std::vector<TraceRecord> seen;
        h.sessions.publish(*h.engine, h.out, [&](const auto& e) { seen.push_back(e); });
        h.out.flush();
        require(seen == h.engine->events() && h.engine->time() == closed->time() + 1, "full observer at closure");
    }
};

CIRCUIT_TEST("frozen feed groups retain status order and give a remaining ordinary command its own turn") {
    for (auto version : releases) for (const auto& factory : {runtime::server_engine_factory(),
            runtime::strict_engine_factory(), oracle::oracle_engine_factory()}) {
        Herd h(version, false, factory);
        h.spawn(4);
        Held held(h, factory);
        h.use(1);
        h.use(0);
        h.use(0);
        held.apply();
        const auto wheat = h.item(items::wheat);
        require(h.owner() == std::vector<Bytes>{h.status(1), h.status(0), h.wire.container_slot(0, 3, 36, {wheat, 2})} &&
                h.observer() == std::vector<Bytes>{h.status(1), h.status(0)}, "two effects but a single final stack");
        held.publish();
        require(h.owner().empty() && h.observer().empty(), "idle turn");
        h.use(2);
        held.apply();
        require(h.owner() == std::vector<Bytes>{h.status(2), h.wire.container_slot(0, 4, 36, {wheat, 1})} &&
                h.observer() == std::vector<Bytes>{h.status(2)}, "the next group sees the earlier debit");
        h.use(3);
        held.finish();
        require(h.owner() == std::vector<Bytes>{h.status(3), h.wire.container_slot(0, 5, 36, {})} &&
                h.observer() == std::vector<Bytes>{h.status(3)} &&
                std::ranges::count(h.engine->events(), love, &TraceRecord::kind) == 4, "only the tail remains");
        h.tick();
        require(h.owner().empty() && h.observer().empty(), "the next active tick cannot repeat old effects");
    }
}

CIRCUIT_TEST("frozen creative feedback requires a matching applied target even without a slot") {
    for (auto version : releases) {
        Herd h(version, true);
        h.spawn(2);
        Held held(h, runtime::server_engine_factory());
        h.use(0);
        const auto input = held.take();
        const auto receipt = h.engine->apply_command_prefix(input);
        require(receipt.slots.empty() && receipt.events.back().kind == love, "creative has a positive verdict and event");
        const auto reject = [&](auto change) {
            auto bad = receipt;
            change(bad.events);
            try { h.sessions.commit_prefix(input, bad); }
            catch (const std::logic_error&) { return; }
            require(false, "malformed animal status accepted");
        };
        reject([](auto& events) { events.back().dimension = DimensionId::the_nether; });
        reject([](auto& events) { ++events.back().a; });
        reject([](auto& events) { ++events.back().b; });
        reject([](auto& events) { ++events.back().c; });
        reject([](auto& events) { events.front().kind = TraceKind::command_rejected; });
        reject([](auto& events) { auto extra = events.back(); ++extra.key.seq; events.push_back(extra); });
        held.publish();
        require(h.owner().empty() && h.observer().empty(), "no partial effect from the rejected receipts");
        h.sessions.commit_prefix(input, receipt);
        held.publish();
        const std::vector<Bytes> once{h.status(0)};
        require(h.owner() == once && h.observer() == once, "both active connections receive the event");
        const auto old = h.bob;
        h.network.leave(old);
        h.connect();
        require(h.bob.slot == old.slot && h.bob.generation != old.generation, "replace the observer generation");
        held.finish();
        const auto replacement = h.sessions.find(h.bob)->number;
        require(h.owner().empty() && h.selected(h.bob, h.cursor, {h.packet("entity_event")}) ==
                std::vector<Bytes>{h.wire.entity_event(replacement, 28)},
                "the replacement only receives its own operator status");
    }
}

CIRCUIT_TEST("animal status follows a current visible mapping and never replays on a new subscription") {
    for (auto version : releases) for (bool return_first : {false, true}) {
        Herd h(version);
        h.spawn();
        h.command("tp Bob 200.5 0 0.5");
        h.tick();
        require(h.sessions.find(h.bob)->position.x == 200.5 &&
                !h.selected(h.bob, h.cursor, {h.packet("remove_entities")}).empty(), "observer lost its old mapping");
        h.network.receive(h.bob, h.play("accept_teleportation").varint(2).take());
        h.tick();
        const auto enter = [&] {
            h.command("tp Bob 0.5 0 0.5");
            h.tick();
            h.network.receive(h.bob, h.play("accept_teleportation").varint(3).take());
            h.tick();
            const auto adds = h.selected(h.bob, h.cursor, {h.packet("add_entity"), h.packet("entity_event")});
            require(std::ranges::any_of(adds, [&](const auto& b) {
                auto p = protocol::open_packet(b).value();
                return p.id == h.packet("add_entity") && p.fields.varint().value() == h.animals.front();
            }), "the animal was actually announced again");
            require(std::ranges::none_of(adds, [&](const auto& b) {
                return protocol::open_packet(b)->id == h.packet("entity_event");
            }), "no historical status on re-entry");
        };
        if (return_first) enter();
        h.owner();
        h.observer();
        Held held(h, runtime::server_engine_factory());
        h.use(0);
        held.apply();
        require(h.owner() == std::vector<Bytes>{
                    h.status(0), h.wire.container_slot(0, 3, 36, {h.item(items::wheat), 3})} &&
                h.observer() == (return_first ? std::vector<Bytes>{h.status(0)} : std::vector<Bytes>{}),
                "the live mapping at delivery decides");
        held.finish();
        require(h.owner().empty() && h.observer().empty(), "no duplicate at closure");
        if (!return_first) enter();
        h.network.leave(h.id);
        h.network.leave(h.bob);
        h.tick();
        const auto state = h.engine->dump();
        Host resumed(version, player_rules, &state);
        resumed.join();
        resumed.tick();
        const std::vector<int> types{resumed.packet("entity_event"), resumed.packet("add_entity")};
        require(resumed.selected(types).empty(), "a cold column has no visible animals before activation");
        resumed.tick();
        const auto frames = resumed.selected(types);
        require(frames.size() == 1 && protocol::open_packet(frames.front())->id == resumed.packet("add_entity"),
                "restoring an animal still in love emits a spawn without status playback");
        resumed.tick();
        require(resumed.selected(types).empty(), "no delayed status after activation");
    }
}

CIRCUIT_TEST("a full output batch preserves the status order and the final partial batch for every recipient") {
    for (auto version : releases) {
        Host h(version, player_rules, nullptr, 1, false, {}, false, 16);
        h.join();
        std::map<net::ConnId, std::size_t> readers{{h.id, 0}};
        for (int i = 1; i < 16; ++i) {
            const auto peer = h.network.connect(h.bundle.protocol);
            const protocol::Uuid uuid{2, static_cast<std::uint64_t>(i)};
            h.network.admit({peer, {uuid.text(), "Viewer" + std::to_string(i), false, {}}, "en_us", 2, 127, 1});
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            readers.emplace(peer->id(), 0);
        }
        h.tick();
        h.selected({});
        std::vector<CommandBody> setup{SetPlayerSlot{player, 36, {items::wheat, 1}}};
        for (int i = 0; i < 257; ++i) setup.push_back(SpawnAnimal{AnimalSpecies::cow, {0.5, 0, 2.5}});
        h.tick(std::move(setup));
        const auto adds = h.selected({h.packet("add_entity")});
        require(adds.size() == 257, "all targets are visible");
        std::vector<Bytes> first;
        for (std::size_t i = 0; i < adds.size(); ++i) {
            first.push_back(h.wire.entity_event(protocol::open_packet(adds[i])->fields.varint().value(), 18));
            h.queue.admit(PlayerFeedAnimal{player, {i + 1}, 0}).value();
        }
        const std::vector<Bytes> last{first.back()};
        first.pop_back();
        for (auto& [to, read] : readers) read = h.network.delivered(to).frames.size();
        h.sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        h.sessions.publish(*h.engine, h.out);
        for (auto& [to, read] : readers)
            require(h.selected(to, read, {h.packet("entity_event")}) == first, "one bounded flush of 4096 deliveries");
        h.out.flush();
        for (auto& [to, read] : readers)
            require(h.selected(to, read, {h.packet("entity_event")}) == last, "the final 16 deliveries arrive once");
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/sound_seed.hpp"
#include "avatar_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::test::avatar {
namespace {
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};

struct Dye : Host {
    net::ConnId bob;
    std::size_t cursor{};
    int sheep{};
    explicit Dye(const char* version, std::uint8_t mode = 0,
                 const runtime::EngineFactory& factory = runtime::server_engine_factory(),
                 std::string_view rules = portal_rules,
                 view::ChunkProjection projection = view::ChunkProjection::current)
        : Host(version, rules, nullptr, mode, true, {}, false, 2, false, factory,
               std::numeric_limits<std::size_t>::max(), projection) {
        join();
        connect();
        tick();
        selected({});
        selected(bob, cursor, {});
    }
    void connect() {
        const auto peer = network.connect(bundle.protocol);
        bob = peer->id();
        network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(bob, play("accept_teleportation").varint(1).take());
        cursor = 0;
    }
    void spawn(int age = 0) {
        tick({SetPlayerSlot{player, 36, {items::red_dye, 4}},
              SetPlayerSlot{player, 45, {items::blue_dye, 4}},
              SpawnAnimal{AnimalSpecies::sheep, {0.5, 0, 2.5}, age}});
        const auto adds = selected({packet("add_entity")});
        require(adds.size() == 1 && adds == selected(bob, cursor, {packet("add_entity")}), "both see the sheep");
        sheep = protocol::open_packet(adds.front())->fields.varint().value();
    }
    void use(int hand) {
        input(play("interact").varint(sheep).varint(0).varint(hand).boolean(false).take());
    }
    Bytes coat(std::uint8_t value, bool full = false) const {
        auto writer = protocol::Writer{};
        writer.varint(packet("set_entity_data")).varint(sheep);
        if (full) writer.u8(5).u8(8).u8(1).u8(9).u8(3).f32(8).u8(15).u8(0).u8(1);
        if (!full || value) writer.u8(17).u8(0).u8(value);
        return writer.u8(255).take();
    }
    std::vector<Bytes> effects(bool actor) {
        const std::vector<int> ids{packet("sound_entity"), packet("set_entity_data"), packet("container_set_slot"),
                                   packet("block_changed_ack")};
        auto result = actor ? selected(ids) : selected(bob, cursor, ids);
        std::erase_if(result, [&](const auto& frame) {
            auto p = protocol::open_packet(frame).value();
            return p.id == packet("set_entity_data") && p.fields.varint().value() != sheep;
        });
        return result;
    }
};

CIRCUIT_TEST("sheep dye reaches nearby witnesses only and precedes the one final coat and the actor debit") {
    for (auto version : releases) for (auto [distance, audible] : {
            std::pair{"16.499", true}, {"16.5", false}, {"16.501", false}, {"-15.499", true}, {"-15.5", false}}) {
        Dye h(version);
        h.command(std::string("tp Bob ") + distance + " 0 2.5");
        h.tick();
        h.network.receive(h.bob, h.play("accept_teleportation").varint(2).take());
        h.tick();
        require(h.sessions.find(h.bob)->position == Vec3{std::stod(distance), 0, 2.5}, "exact listener feet");
        h.spawn();
        h.use(0);
        h.use(0);
        h.use(1);
        h.tick();
        const auto owner = h.effects(true);
        require(owner.size() == 3 && owner.front() == h.coat(11), "only the last coat before both slots");
        for (auto i : {1, 2}) {
            auto p = protocol::open_packet(owner.at(i)).value();
            require(p.id == h.packet("container_set_slot") && p.fields.varint().value() == 0, "personal inventory");
            p.fields.varint().value();
            require(p.fields.i16().value() == (i == 1 ? 36 : 45) && p.fields.varint().value() == 3 &&
                    p.fields.varint().value() == h.item(i == 1 ? items::red_dye : items::blue_dye),
                    "one consumed from the correct hand, repeated red cost nothing");
        }
        std::vector<Bytes> expected;
        if (audible) for (int i : {0, 1}) expected.push_back(h.wire.sheep_dye_sound(h.sheep, server::scatter(i)));
        expected.push_back(h.coat(11));
        require(h.effects(false) == expected, "two successful sounds within sixteen blocks, no shared slots");
        h.use(1);
        h.tick();
        require(h.effects(true).empty() && h.effects(false).empty(), "same-color rejection is silent");
    }
}

CIRCUIT_TEST("sheep dye preserves the wool color through shearing and checkpoint restore") {
    for (auto version : releases) {
        Dye h(version);
        h.spawn();
        h.use(0);
        h.tick();
        h.tick({SetPlayerSlot{player, 45, {items::shears, 1}}});
        h.effects(true);
        h.effects(false);
        h.use(1);
        h.tick();
        const auto drops = h.engine->dump().level(level).entities;
        require(std::ranges::any_of(drops, [](const Entity& e) {
            return e.kind == EntityKind::item && e.item().stack.item == items::red_wool;
        }), "shearing a red sheep really drops red wool");
        require(h.effects(false) == std::vector<Bytes>{h.wire.shear_sound(h.sheep, false, server::scatter(1)), h.coat(30)},
                "the normal cut sound and red shorn flag");
        h.effects(true);
        h.use(0);
        h.tick();
        require(h.effects(true).empty() && h.effects(false).empty(), "no dye interaction with shorn wool");
        storage::Checkpoint state{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        auto saved = storage::decode_checkpoint(storage::encode_checkpoint(state)).value();
        Host reopened(version, portal_rules, &saved.state);
        reopened.join();
        reopened.tick();
        reopened.tick();
        const auto images = reopened.selected({h.packet("set_entity_data"), h.packet("sound_entity")});
        int seen{};
        for (const auto& image : images) {
            auto p = protocol::open_packet(image).value();
            require(p.id != h.packet("sound_entity"), "restore is silent");
            h.sheep = p.fields.varint().value();
            if (image == h.coat(30, true)) ++seen;
        }
        require(seen == 1, "one full colored and shorn image after restore");
    }
}

CIRCUIT_TEST("sheep dye under a frozen clock validates linked colors before publishing and never replays a sound") {
    for (auto version : releases) for (const auto& factory : {runtime::strict_engine_factory(),
                                                            oracle::oracle_engine_factory()}) {
        Dye h(version, 1, factory);
        h.spawn(-400);
        const auto state = h.engine->dump();
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        auto closed = factory(h.bundle, 7, options, &state);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::state, h.out);
        const auto publish = [&] {
            h.sessions.publish(*closed, h.out);
            h.out.flush();
        };
        for (int hand : {0, 1}) {
            h.use(hand);
            h.sessions.process(h.network, h.out, *closed);
            const auto input = h.queue.drain();
            const auto receipt = h.engine->apply_command_prefix(input);
            const auto& events = receipt.events;
            require(receipt.slots.empty() && events.size() == 3 && events[1].kind == TraceKind::sheep_dyed &&
                    events[2].kind == TraceKind::sheep_wool_changed, "creative child dye without slots");
            const auto reject = [&](auto edit) {
                auto bad = receipt;
                edit(bad.events);
                try { h.sessions.commit_prefix(input, bad); }
                catch (const std::logic_error&) { return; }
                require(false, "bad wool group admitted");
            };
            reject([](auto& v) { v.pop_back(); });
            reject([](auto& v) { v.erase(v.begin() + 1); });
            reject([](auto& v) { ++v.at(1).b; });
            reject([](auto& v) { ++v.back().key.seq; });
            reject([](auto& v) { ++v.back().pos.x; });
            reject([](auto& v) { ++v.back().a; });
            reject([](auto& v) { v.back().b = 16; });
            reject([](auto& v) { v.back().c = v.back().b; });
            if (hand) reject([](auto& v) { v.back().c = 2; });
            publish();
            require(h.effects(true).empty() && h.effects(false).empty(), "a malformed group leaves no effect");
            h.sessions.commit_prefix(input, receipt);
            publish();
            const auto coat = h.coat(hand ? 11 : 14);
            require(h.effects(true) == std::vector<Bytes>{coat} &&
                    h.effects(false) == std::vector<Bytes>{h.wire.sheep_dye_sound(h.sheep, server::scatter(hand)), coat},
                    "one audience event and both colors without a world step");
            publish();
            require(h.effects(true).empty() && h.effects(false).empty(), "no idle resends");
        }
        h.sessions.ticking({20, false, 0}, view::Sessions::TickNotice::state, h.out);
        h.sessions.process(h.network, h.out, *closed);
        h.sessions.prepare_tick(*closed);
        h.engine->advance(h.queue.drain());
        std::vector<TraceRecord> seen;
        h.sessions.publish(*h.engine, h.out, [&](const auto& event) { seen.push_back(event); });
        h.out.flush();
        require(seen == h.engine->events() && h.effects(true).empty() && h.effects(false).empty(),
                "the full observer still receives both pairs, clients get no replay");
    }
}

CIRCUIT_TEST("sheep dye leaves old rules and the first projection without new feedback") {
    for (auto version : releases) for (auto rules : {portal_rules, player_rules}) {
        Dye h(version, 1, runtime::server_engine_factory(), rules,
              rules == portal_rules ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
        h.spawn();
        h.tick({PlayerUseAnimal{player, {1}, 0, true}});
        require(h.effects(true).empty() && h.effects(false).empty(), "no new feedback before current v15");
    }
}
} // namespace
} // namespace circuit::test::avatar

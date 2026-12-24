// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/sensor_data.hpp"
#include <circuit/contracts/conduit_event.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("conduit sound holders and the victim-side injury link are versioned") {
    using enum conduit_event::Action;
    for (int protocol : {769, 772}) {
        server::Wire wire(protocol);
        TraceRecord event{};
        event.kind = TraceKind::conduit_sound;
        event.key.phase = Phase::block_entities;
        event.pos = {0, -60, 2};
        int n = 0;
        for (auto action : {activate, ambient, short_ambient, attack, deactivate}) {
            event.a = action == attack ? 81 : 0;
            const auto at = action == attack ? Vec3{.5, -60., 2.875} : Vec3{.5, -59.5, 2.5};
            event.c = contact_position::encode(std::to_underlying(action), at);
            const auto expected = circuit::protocol::Writer{}.varint(protocol == 769 ? 0x6f : 0x6e)
                .varint((protocol == 769 ? 336 : 338) + ++n).varint(4).i32(4)
                .i32(event.a ? -480 : -476).i32(event.a ? 23 : 20).f32(1.f).f32(1.f).i64(-2).take();
            require(wire.conduit_sound(event, -2) == expected, "holder, category and source at victim feet or core center");
            if (action != attack) continue;
            auto first = event;
            first.kind = TraceKind::animal_arrow_sound;
            ++first.key.seq;
            first.c = animal_arrow_event::zombie;
            auto second = first;
            second.kind = TraceKind::animal_magic_hurt;
            ++second.key.seq;
            require(conduit_event::strike(event, first, second), "contiguous magic strike");
            ++second.a;
            require(!conduit_event::strike(event, first, second), "foreign target");
            --second.a;
            ++second.key.seq;
            require(!conduit_event::strike(event, first, second), "unlinked target");
            event.a = 0;
            require(!conduit_event::sound(event), "attack needs a target");
        }
        event.b = 1;
        require(!conduit_event::sound(event), "reserved field");
        event.b = 0;
        event.key.phase = Phase::commands;
        require(!conduit_event::sound(event), "wrong phase");
    }
}

CIRCUIT_TEST("a wet conduit sends one empty tile and only bystanders hear the placement even while frozen") {
    constexpr BlockPos base{0, 0, 1}, target{0, 0, 2};
    constexpr auto level = DimensionId::overworld;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool frozen : {false, true}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        std::size_t read{};
        h.network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.tick({place(base, blocks::stone()), place(target, blocks::water_source()),
                SetPlayerSlot{player, hotbar_first, {items::conduit, 1}}});
        h.tick();
        h.selected({});
        h.selected(bob, read, {});
        if (frozen) h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const std::vector ids{h.packet("sound"), h.packet("block_entity_data")};
        const auto expect = [&](bool active) {
            const auto actor = h.selected(ids);
            const auto observer = h.selected(bob, read, ids);
            if (!active) {
                require(actor.empty() && observer.empty(), "no repeat at the next publish or on thaw");
                return;
            }
            const auto tile = h.wire.block_entity_data({0, 0, 2}, 26, server::conduit_data({}, h.bundle.protocol));
            require(actor.size() == 1 && actor.front() == tile && observer.size() == 2 &&
                    std::ranges::count(observer, tile) == 1, "same tile on both clients");
            const auto& actual = observer[observer.front() == tile ? 1 : 0];
            const auto expected = protocol::Writer{}.varint(h.packet("sound"))
                .varint(h.bundle.protocol == 769 ? 1407 : 1448).varint(4).i32(4).i32(4).i32(20)
                .f32(1.f).f32(.8f).i64(0).take();
            require(actual.size() == expected.size() && std::equal(expected.begin(), expected.end() - 8, actual.begin()),
                    "predicted placement excluded from the actor");
        };
        h.input(h.play("use_item_on").varint(0).position({base.x, base.y, base.z}).varint(3)
                .f32(.5f).f32(.5f).f32(1.f).boolean(false).boolean(false).varint(1).take());
        if (frozen) {
            runtime::EngineOptions options;
            options.overworld_floor_y = -1;
            const auto before = h.engine->dump();
            auto closed = engine_under_test()(h.bundle, 7, options, &before);
            h.sessions.process(h.network, h.out, *closed);
            const auto commands = h.queue.drain();
            require(commands.size() == 1 && contracts::get<PlayerUse>(commands[0].body).place_item == items::conduit,
                    "restricted placement retains the item");
            const auto receipt = h.engine->apply_command_prefix(commands);
            require(receipt.conduits.size() == 1 && !receipt.conduits.at({level, target}), "new empty target");
            for (int i : {1, 2, 3}) {
                auto bad = receipt;
                if (i == 1) bad.conduits.clear();
                if (i == 2) bad.conduits.at({level, target}) = circuit::entity::Uuid{1, 2};
                if (i == 3) for (auto& e : bad.events) if (e.kind == TraceKind::conduit_place) ++e.b;
                bool invalid{};
                try { h.sessions.commit_prefix(commands, bad); }
                catch (const std::logic_error&) { invalid = true; }
                require(invalid, "missing or foreign target and foreign actor cannot commit");
            }
            h.sessions.commit_prefix(commands, receipt);
            for (bool first : {true, false}) {
                h.sessions.publish(*closed, h.out);
                h.out.flush();
                expect(first);
            }
            h.engine->advance({});
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            expect(false);
        } else {
            h.tick();
            expect(true);
        }
        const auto state = h.engine->block(level, target).value();
        require(conduit::block(state) && waterlogged_block(state) && h.engine->player(player)->slots[hotbar_first].empty(),
                "one debit, water remains");
    }
}
} // namespace
} // namespace circuit::test::avatar

// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/copper_bulb.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("copper bulbs use separate versioned holders for switching on, off and placement") {
    for (auto protocol : {769, 772}) {
        server::Wire wire(protocol);
        TraceRecord event{};
        event.kind = TraceKind::copper_bulb_sound;
        event.key.phase = Phase::commands;
        event.pos = {0, -60, 2};
        for (auto code : {1, 0, 2}) {
            event.a = code;
            event.b = code == 2 ? 17 : 0;
            const auto holder = (protocol == 769 ? 0 : 2) + (code == 2 ? 344 : (code ? 347 : 348));
            const auto bytes = circuit::protocol::Writer{}.varint(protocol == 769 ? 0x6f : 0x6e)
                .varint(holder).varint(4).i32(4).i32(-476).i32(20).f32(1.f).f32(code == 2 ? .8f : 1.f).i64(14).take();
            require(wire.bulb_sound(event, 14) == bytes, "measured holder, block center, volume and pitch");
        }
        const auto reject = [&] {
            bool invalid{};
            try { static_cast<void>(wire.bulb_sound(event, 1)); }
            catch (const std::invalid_argument&) { invalid = true; }
            require(invalid, "invalid cue rejected");
        };
        event.a = 0;
        reject();
        event.a = 2;
        event.key.phase = Phase::entities;
        reject();
        event.key.phase = Phase::commands;
        event.b = 0;
        reject();
        event.a = 3;
        reject();
    }
}

CIRCUIT_TEST("a powered copper bulb switches for both clients and plays placement only to bystanders") {
    constexpr BlockPos base{0, 0, 1}, target{0, 0, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool frozen : {false, true}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        std::size_t read{};
        h.network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.tick({place(base, blocks::redstone_block()),
                SetPlayerSlot{player, hotbar_first, {items::waxed_oxidized_copper_bulb, 1}}});
        h.tick();
        h.selected({});
        h.selected(bob, read, {});
        if (frozen) h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const std::vector ids{h.packet("sound")};
        const auto expect = [&](bool active) {
            const auto actor = h.selected(ids);
            const auto observer = h.selected(bob, read, ids);
            if (!active) {
                require(actor.empty() && observer.empty(), "no repeat at the next publish or on thaw");
                return;
            }
            require(actor.size() == 1 && observer.size() == 2 && actor[0] == observer[0],
                    "the toggle has the same seed for both listeners");
            for (int i : {0, 1}) {
                TraceRecord cue{};
                cue.kind = TraceKind::copper_bulb_sound;
                cue.key.phase = Phase::commands;
                cue.pos = target;
                cue.a = i + 1;
                cue.b = i ? player.hi : 0;
                cue.c = i ? player.lo : 0;
                const auto bytes = h.wire.bulb_sound(cue, 0);
                require(observer[i].size() == bytes.size() &&
                        std::equal(bytes.begin(), bytes.end() - 8, observer[i].begin()),
                        "rising edge before placement");
            }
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
            require(commands.size() == 1 && contracts::get<PlayerUse>(commands[0].body).place_item ==
                    items::waxed_oxidized_copper_bulb, "restricted placement names the precise item");
            const auto receipt = h.engine->apply_command_prefix(commands);
            for (int i : {1, 2}) {
                auto bad = receipt;
                for (auto& e : bad.events) if (e.kind == TraceKind::copper_bulb_sound && e.a == std::uint64_t(i)) {
                    if (i == 1) e.a = 0;
                    else ++e.b;
                }
                bool invalid{};
                try { h.sessions.commit_prefix(commands, bad); }
                catch (const std::logic_error&) { invalid = true; }
                require(invalid, "wrong edge or wrong actor cannot commit");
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
        require(bulb::signal(h.engine->block(DimensionId::overworld, target).value()) == 15 &&
                h.engine->player(player)->slots[hotbar_first].empty(), "the lit bulb costs one item");
    }
}
} // namespace
} // namespace circuit::test::avatar

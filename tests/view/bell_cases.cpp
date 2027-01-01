// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/bell.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("bell holders distinguish the bell and the supporting frame") {
    for (auto version : {769, 772}) {
        server::Wire wire(version);
        TraceRecord cue{};
        cue.key.phase = Phase::commands;
        cue.kind = TraceKind::bell_sound;
        cue.pos = {0, -60, 2};
        const auto expect = [&](int holder, float volume, float pitch) {
            const auto bytes = protocol::Writer{}.varint(version == 769 ? 0x6f : 0x6e).varint(holder).varint(4)
                                .i32(4).i32(-476).i32(20).f32(volume).f32(pitch).i64(13).take();
            require(wire.bell_sound(cue, 13) == bytes, "measured block center, volume and pitch");
        };
        const auto reject = [&] {
            bool invalid{};
            try { static_cast<void>(wire.bell_sound(cue, 13)); }
            catch (const std::invalid_argument&) { invalid = true; }
            require(invalid, "invalid cue rejected");
        };
        expect(156, 2.f, 1.f);
        cue.b = 1;
        reject();
        cue.a = 1;
        expect(52, .65f, .8f);
        cue.key.phase = Phase::entities;
        reject();
        cue.kind = TraceKind::bell_swing;
        reject();
    }
}

CIRCUIT_TEST("a center hit on the north face of a default bell counts one ring") {
    // progress/statistics, "use bell". The recorded cursor is halfway up
    // the face, within the part of a floor bell that can be struck.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.tick({place({0, 0, 2}, registry_block("bell"))});
        const auto rings = [&] {
            return h.engine->player(player)->statistics.get(StatisticKind::custom, "minecraft:bell_ring");
        };
        const auto before = rings();
        h.input(h.play("use_item_on").varint(0).position({0, 0, 2}).varint(2)
                .f32(.5f).f32(.5f).f32(.5f).boolean(false).boolean(false).varint(1).take());
        h.tick();
        h.tick();
        require(rings() == before + 1, "one bell_ring for the recorded click");
    }
}

CIRCUIT_TEST("bell placement excludes the actor and frozen ringing defers the swing but plays its sound once") {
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
        h.tick({place(base, blocks::stone()), SetPlayerSlot{player, hotbar_first, {items::bell, 1}}});
        h.tick();
        h.selected({});
        h.selected(bob, read, {});
        if (frozen) h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const std::vector ids{h.packet("sound"), h.packet("block_event")};
        const auto swing = h.wire.block_event({0, 0, 2}, 1, 4, h.bundle.protocol == 769 ? 811 : 816);
        const auto expect = [&](bool place, bool sound, bool move) {
            const auto actor = h.selected(ids);
            const auto observer = h.selected(bob, read, ids);
            require(observer.size() == static_cast<std::size_t>(sound + move) &&
                    (place ? actor.empty() : actor == observer), "only placement excludes the actor");
            if (sound) {
                TraceRecord cue{};
                cue.kind = TraceKind::bell_sound;
                cue.key.phase = Phase::commands;
                cue.pos = target;
                cue.a = place;
                const auto bytes = h.wire.bell_sound(cue, 0);
                require(observer[0].size() == bytes.size() &&
                        std::equal(bytes.begin(), bytes.end() - 8, observer[0].begin()), "bell sound precedes animation");
            }
            if (move) require(observer.back() == swing, "horizontal face and versioned block number");
        };
        for (bool mounting : {true, false}) {
            const auto p = mounting ? base : target;
            h.input(h.play("use_item_on").varint(0).position({p.x, p.y, p.z}).varint(mounting ? 3 : 4)
                    .f32(mounting ? .5f : 0.f).f32(.5f).f32(mounting ? 1.f : .5f)
                    .boolean(false).boolean(false).varint(mounting ? 1 : 2).take());
            if (!frozen) {
                h.tick();
                expect(mounting, true, !mounting);
            } else {
                runtime::EngineOptions options;
                options.overworld_floor_y = -1;
                const auto before = h.engine->dump();
                auto closed = engine_under_test()(h.bundle, 7, options, &before);
                h.sessions.process(h.network, h.out, *closed);
                const auto commands = h.queue.drain();
                require(commands.size() == 1, "one frozen input");
                const auto& use = contracts::get<PlayerUse>(commands.front().body);
                require(use.mount_bell_only == mounting && use.ring_bell_only != mounting, "restricted hand action");
                const auto receipt = h.engine->apply_command_prefix(commands);
                auto bad = receipt;
                for (auto& e : bad.events) if (e.kind == TraceKind::bell_sound) ++e.pos.x;
                bool refused{};
                try { h.sessions.commit_prefix(commands, bad); }
                catch (const std::logic_error&) { refused = true; }
                require(refused, "misplaced cue cannot commit");
                h.sessions.commit_prefix(commands, receipt);
                for (int pass : {0, 1}) {
                    h.sessions.publish(*closed, h.out);
                    h.out.flush();
                    expect(mounting, !pass, false);
                }
                h.engine->advance({});
                h.sessions.publish(*h.engine, h.out);
                h.out.flush();
                expect(mounting, false, !mounting);
            }
            require(bell::present(h.engine->block(DimensionId::overworld, target).value()) &&
                    h.engine->player(player)->slots[hotbar_first].empty(), "one bell mounted");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

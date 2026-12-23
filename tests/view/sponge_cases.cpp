// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <bit>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("sponge sounds keep the measured block holders and exact drying pitch") {
    for (auto version : {769, 772}) {
        server::Wire wire(version);
        const bool old = version == 769;
        TraceRecord cue{};
        cue.key.phase = Phase::commands;
        cue.kind = TraceKind::sponge_sound;
        cue.pos = {0, -60, 2};
        const auto expect = [&](int holder, float pitch) {
            const auto bytes = protocol::Writer{}.varint(old ? 0x6f : 0x6e).varint(holder).varint(4)
                                .i32(4).i32(-476).i32(20).f32(1.f).f32(pitch).i64(23).take();
            require(wire.sponge_sound(cue, 23) == bytes, "block sound, center, pitch and volume");
        };
        const auto reject = [&] {
            bool thrown = false;
            try { static_cast<void>(wire.sponge_sound(cue, 0)); }
            catch (const std::invalid_argument&) { thrown = true; }
            require(thrown, "refuse invalid action metadata");
        };
        expect(old ? 1395 : 1436, 1);
        cue.b = 1;
        reject();
        cue.a = 2;
        expect(old ? 1393 : 1434, .8f);
        cue.a = 3;
        expect(old ? 1569 : 1610, .8f);
        cue.a = 1;
        constexpr float pitch = .8270343542098999f;
        cue.b = std::bit_cast<std::uint32_t>(pitch);
        reject();
        cue.dimension = DimensionId::the_nether;
        expect(old ? 1566 : 1607, pitch);
        cue.b |= 1ULL << 32;
        reject();
        cue.b = 0x7fc00000;
        reject();
    }
}

CIRCUIT_TEST("sponge placement keeps both passes audible but excludes its actor from the final placement sound") {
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
        h.tick({place(base, blocks::stone()), place({-1, 0, 2}, blocks::water_source()),
                place({1, 0, 2}, blocks::water_source()), SetPlayerSlot{player, hotbar_first, {items::sponge, 2}}});
        h.tick();
        h.selected({});
        h.selected(bob, read, {});
        const auto expect = [&](auto events) {
            const auto cues = of_kind(events, TraceKind::sponge_sound);
            require(cues.size() == 3 && cues[0].a == 0 && cues[1].a == 0 && cues[2].a == 3 &&
                    PlayerKey{cues[2].b, cues[2].c} == player, "two absorptions then one wet placement");
            const auto actor = h.selected({h.packet("sound")});
            const auto witness = h.selected(bob, read, {h.packet("sound")});
            require(actor.size() == 2 && witness.size() == 3 &&
                    std::equal(actor.begin(), actor.end(), witness.begin()), "only placement is client predicted");
            for (std::size_t i = 0; i < witness.size(); ++i) {
                const auto bytes = h.wire.sponge_sound(cues[i], 0);
                require(witness[i].size() == bytes.size() && std::equal(bytes.begin(), bytes.end() - 8, witness[i].begin()),
                        "the post-absorption material selects the sound");
            }
        };
        if (frozen) h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        h.input(h.play("use_item_on").varint(0).position({base.x, base.y, base.z}).varint(3)
                .f32(.5f).f32(.5f).f32(1.f).boolean(false).boolean(false).varint(1).take());
        if (!frozen) {
            h.tick();
            expect(h.engine->events());
        } else {
            runtime::EngineOptions options;
            options.overworld_floor_y = -1;
            const auto before = h.engine->dump();
            auto closed = engine_under_test()(h.bundle, 7, options, &before);
            h.sessions.process(h.network, h.out, *closed);
            const auto commands = h.queue.drain();
            require(commands.size() == 1 && contracts::get<PlayerUse>(commands.front().body).sponge_only,
                    "frozen surface placement");
            const auto receipt = h.engine->apply_command_prefix(commands);
            auto bad = receipt;
            for (auto& e : bad.events) if (e.kind == TraceKind::sponge_sound && e.a == 3) e.a = 2;
            bool refused = false;
            try { h.sessions.commit_prefix(commands, bad); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "dry placement feedback after wetting cannot commit");
            h.sessions.commit_prefix(commands, receipt);
            h.sessions.publish(*closed, h.out);
            h.out.flush();
            expect(receipt.events);
            h.engine->advance({});
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            require(h.selected({h.packet("sound")}).empty() && h.selected(bob, read, {h.packet("sound")}).empty(),
                    "no repetition on thaw");
        }
        const auto state = h.engine->block(DimensionId::overworld, target).value();
        require(registry::game_name(*registry::block_of(state.registry_state())) == "wet_sponge" &&
                h.engine->player(player)->slots[hotbar_first].count == 1, "a single debit and a wet block");
    }
}
} // namespace
} // namespace circuit::test::avatar

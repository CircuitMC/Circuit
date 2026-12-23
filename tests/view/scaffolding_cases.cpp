// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/scaffolding.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("scaffolding sound, inside hits and extended targets survive a frozen command receipt") {
    constexpr BlockPos base{0, 0, 1}, target{0, 1, 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool frozen : {false, true}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        std::size_t read{};
        h.network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.tick({place(base, blocks::stone()), SetPlayerSlot{player, hotbar_first, {items::scaffolding, 2}}});
        h.tick();
        h.selected({});
        h.selected(bob, read, {});
        if (frozen) h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const std::vector ids{h.packet("sound")};
        for (int step = 0; step < 2; ++step) {
            const auto clicked = step ? target : base;
            const auto placed = clicked.relative(Direction::up);
            const auto expect = [&](bool audible) {
                const auto actor = h.selected(ids);
                const auto observer = h.selected(bob, read, ids);
                require(actor.empty() && observer.size() == std::size_t(audible), "local placement is predicted once");
                if (!audible) return;
                const auto bytes = protocol::Writer{}.varint(h.packet("sound"))
                    .varint(h.bundle.protocol == 769 ? 1220 : 1260).varint(4)
                    .i32(placed.x * 8 + 4).i32(placed.y * 8 + 4).i32(placed.z * 8 + 4)
                    .f32(1.f).f32(.8f).i64(0).take();
                require(observer.front().size() == bytes.size() &&
                        std::equal(bytes.begin(), bytes.end() - 8, observer.front().begin()), "the actual extension sounds");
            };
            h.input(h.play("use_item_on").varint(0).position({clicked.x, clicked.y, clicked.z}).varint(step ? 3 : 1)
                    .f32(.5f).f32(step ? .5f : 1.f).f32(step ? 1.f : .5f)
                    .boolean(step != 0).boolean(false).varint(step + 1).take());
            if (frozen) {
                runtime::EngineOptions options;
                options.overworld_floor_y = -1;
                const auto before = h.engine->dump();
                auto closed = engine_under_test()(h.bundle, 7, options, &before);
                h.sessions.process(h.network, h.out, *closed);
                const auto commands = h.queue.drain();
                require(commands.size() == 1, "one frozen input");
                const auto& use = contracts::get<PlayerUse>(commands.front().body);
                require(use.scaffold_only && use.scaffold_inside == bool(step), "restricted hit retains the inside bit");
                const auto receipt = h.engine->apply_command_prefix(commands);
                for (unsigned fault = 0; fault < 4; ++fault) {
                    auto bad = receipt;
                    for (auto& e : bad.events) if (e.kind == TraceKind::scaffold_place) {
                        if (fault == 0) ++e.pos.x;
                        if (fault == 1) e.a |= 1ULL << 36;
                        if (fault == 2) ++e.c;
                        if (fault == 3) e.kind = TraceKind::level_event;
                    }
                    bool refused{};
                    try { h.sessions.commit_prefix(commands, bad); }
                    catch (const std::logic_error&) { refused = true; }
                    require(refused, "wrong cell, state or actor, or missing sound cannot commit");
                }
                h.sessions.commit_prefix(commands, receipt);
                for (int pass : {0, 1}) {
                    h.sessions.publish(*closed, h.out);
                    h.out.flush();
                    expect(!pass);
                }
                h.engine->advance({});
                h.sessions.publish(*h.engine, h.out);
                h.out.flush();
                expect(false);
            } else {
                h.tick();
                expect(true);
            }
            require(scaffold::present(h.engine->block(DimensionId::overworld, placed).value()) &&
                    h.engine->player(player)->slots[hotbar_first].count == 1 - step, "one debit and one placement");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar

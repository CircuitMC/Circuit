// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/contracts/tripwire.hpp>
#include <array>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("tripwire hook sounds use the captured block holders, centers, volumes and pitches") {
    for (auto protocol_id : {769, 772}) {
        const bool old = protocol_id == 769;
        server::Wire wire(protocol_id);
        TraceRecord cue{};
        cue.kind = TraceKind::tripwire_sound;
        cue.pos = {-2, -60, 2};
        const auto check = [&](tripwire::Action action, int holder, float pitch) {
            cue.a = std::to_underlying(action);
            cue.b = action == tripwire::Action::detach ? std::bit_cast<std::uint32_t>(pitch) : 0;
            const auto expected = protocol::Writer{}.varint(old ? 0x6f : 0x6e).varint(holder).varint(4)
                                      .i32(-12).i32(-476).i32(20).f32(.4f).f32(pitch).i64(65).take();
            require(wire.hook_sound(cue, 65) == expected, "hook packet");
        };
        check(tripwire::Action::attach, old ? 1433 : 1474, .7f);
        check(tripwire::Action::power_on, old ? 1435 : 1476, .6f);
        check(tripwire::Action::power_off, old ? 1434 : 1475, .5f);
        check(tripwire::Action::detach, old ? 1436 : 1477, old ? 1.2000911235809326f : 1.1638020277023315f);
    }
}

CIRCUIT_TEST("frozen tripwire placement publishes each hook once and rejects corrupt feedback before thaw") {
    constexpr BlockPos base{0, 0, 1}, far{0, 0, 5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        const auto block = [&](std::string_view name) { return registry::find_block(h.bundle.schema.content_release, name).value(); };
        const auto hook = block("tripwire_hook");
        const auto string = BlockState::registered(registry::block(block("tripwire")).default_state);
        const std::array<registry::Property, 1> face{{{"facing", "north"}}};
        h.tick(); // the player's arrival loads the column
        h.tick({place(base, blocks::stone()), place({0, 0, 6}, blocks::stone()),
                place(far, BlockState::registered(registry::state_of(hook, face).value())),
                place({0, 0, 4}, string), place({0, 0, 3}, string),
                SetPlayerSlot{player, hotbar_first, {items::tripwire_hook, 2}}});
        h.tick();
        h.selected({});
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        const auto initial = h.engine->dump();
        auto closed = engine_under_test()(h.bundle, 7, options, &initial);
        h.input(h.play("use_item_on").varint(0).position({base.x, base.y, base.z}).varint(3)
                .f32(.5f).f32(.5f).f32(1.f).boolean(false).boolean(false).varint(1).take());
        h.sessions.process(h.network, h.out, *closed);
        const auto commands = h.queue.drain();
        require(commands.size() == 1 && contracts::get<PlayerUse>(commands.front().body).tripwire_only, "one hand placement");
        const auto receipt = h.engine->apply_command_prefix(commands);
        const auto cues = of_kind(receipt.events, TraceKind::tripwire_sound);
        require(cues.size() == 2 && cues[0].pos == far && cues[1].pos == BlockPos{0, 0, 2}, "remote hook first");
        for (auto target : {TraceKind::player_slot_changed, TraceKind::tripwire_sound}) {
            auto bad = receipt;
            for (auto& e : bad.events) if (e.kind == target) e.c ^= 1ULL << 52;
            bool refused = false;
            try { h.sessions.commit_prefix(commands, bad); }
            catch (const std::logic_error&) { refused = true; }
            require(refused, "corrupt action refused");
        }
        h.sessions.commit_prefix(commands, receipt);
        for (int pass : {0, 1}) {
            h.sessions.publish(*closed, h.out);
            h.out.flush();
            const auto got = h.selected({h.packet("sound")});
            if (pass) require(got.empty(), "no repetition in a second publication");
            else {
                require(got.size() == 2, "both hooks in range");
                for (std::size_t i = 0; i < got.size(); ++i) {
                    const auto expected = h.wire.hook_sound(cues[i], 0);
                    require(got[i].size() == expected.size() &&
                            std::equal(expected.begin(), expected.end() - 8, got[i].begin()), "hook cue before seed");
                }
            }
        }
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected({h.packet("sound")}).empty() &&
                h.engine->player(player)->slots[hotbar_first] == ItemStack{items::tripwire_hook, 1}, "one debit on thaw");
    }
}
} // namespace
} // namespace circuit::test::avatar
